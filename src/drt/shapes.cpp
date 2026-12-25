#include "drt/shapes.h"

#include <algorithm>
#include <cmath>

#include "util/log.h"
#include "util/parallel.h"

namespace hue {

void BinIndex::build(const Rect& a, int bin, const std::vector<DShape>& s) {
  s_ = &s;
  org_ = Point(a.lx, a.ly);
  bin_ = std::max(1, bin);
  nx_ = std::max(1, a.w() / bin_ + 1);
  ny_ = std::max(1, a.h() / bin_ + 1);
  start_.assign((size_t)nx_ * ny_ + 1, 0);
  auto each = [&](const Rect& r, auto&& f) {
    int x0 = bx(r.lx), x1 = bx(r.hx), y0 = by(r.ly), y1 = by(r.hy);
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) f((size_t)y * nx_ + x);
  };
  for (auto& q : s) each(q.r, [&](size_t b) { start_[b + 1]++; });
  for (size_t i = 1; i < start_.size(); i++) start_[i] += start_[i - 1];
  item_.resize(start_.back());
  std::vector<int> pos(start_.begin(), start_.end() - 1);
  for (size_t i = 0; i < s.size(); i++) each(s[i].r, [&](size_t b) { item_[pos[b]++] = (int)i; });
}

void LayerShapes::index(const Db& db) {
  idx.assign(s.size(), {});
  parallelDynamic((int)s.size(), [&](int l, int) {
    if (s[l].empty()) return;
    int p = db.tech.layers[l].isRouting() ? db.tech.layers[l].pitch() : db.tech.layers[l].level > 0 ? db.tech.rl(db.tech.layers[l].level).pitch() : 100;
    idx[l].build(db.die, std::max(8 * p, db.die.maxDim() / 2000), s[l]);
  });
}

void collectFixed(const Db& db, LayerShapes& out) {
  const Tech& T = db.tech;
  out.s.assign(T.layers.size(), {});
  const uint8_t obs = T.obsMinSpacing ? DShape::OBS : DShape::FIXED;
  auto keep = [&](int l) { return T.layers[l].isRouting() || T.layers[l].isCut(); };
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat == PStat::NONE) continue;
    const Macro& m = db.mac(I);
    for (size_t t = 0; t < m.terms.size(); t++) {
      int net = I.pins.empty() || I.pins[t] < 0 ? -1 : db.pins[I.pins[t]].net;
      for (auto& s : m.terms[t].shapes) if (keep(s.layer)) out.s[s.layer].push_back({db.termRect(I, s.r), net, DShape::FIXED, (int)i});
    }
    for (auto& s : m.obsOpen) if (keep(s.layer)) out.s[s.layer].push_back({db.termRect(I, s.r), -1, obs, (int)i});
  }
  for (size_t i = 0; i < db.ports.size(); i++) {
    const Port& p = db.ports[i];
    if (p.dead || !p.placed) continue;
    int net = p.pin >= 0 ? db.pins[p.pin].net : -1;
    if (p.layer >= 0) out.s[p.layer].push_back({p.box, net, DShape::FIXED, 1000000000 + (int)i});
    for (auto& s : p.extra) if (keep(s.layer)) out.s[s.layer].push_back({s.r, net, DShape::FIXED, 1000000000 + (int)i});
  }
  for (size_t n = 0; n < db.nets.size(); n++) {
    const Net& N = db.nets[n];
    if (N.dead) continue;
    for (auto& w : N.swires) out.s[w.layer].push_back({w.r, (int)n, DShape::FIXED, -1});
    for (auto& v : N.svias) {
      const ViaDef& d = T.vias[v.via];
      for (auto& r : d.botR) out.s[d.bot].push_back({r.shift(v.p.x, v.p.y), (int)n, DShape::FIXED, -1});
      for (auto& r : d.cutR) out.s[d.cut].push_back({r.shift(v.p.x, v.p.y), (int)n, DShape::FIXED, -1});
      for (auto& r : d.topR) out.s[d.top].push_back({r.shift(v.p.x, v.p.y), (int)n, DShape::FIXED, -1});
    }
  }
  for (auto& b : db.rblocks) if (keep(b.layer)) out.s[b.layer].push_back({b.r, -1, obs, -1});
  out.index(db);
}

void netShapes(const Db& db, int n, std::vector<std::vector<DShape>>& out) {
  const Net& N = db.nets[n];
  const Tech& T = db.tech;
  for (auto& w : N.wires) out[w.layer].push_back({w.rect(), n, DShape::WIRE, -1});
  for (auto& v : N.vias) {
    const ViaDef& d = T.vias[v.via];
    for (auto& r : d.botR) out[d.bot].push_back({r.shift(v.p.x, v.p.y), n, DShape::VIA, -1});
    for (auto& r : d.cutR) out[d.cut].push_back({r.shift(v.p.x, v.p.y), n, DShape::VIA, -1});
    for (auto& r : d.topR) out[d.top].push_back({r.shift(v.p.x, v.p.y), n, DShape::VIA, -1});
  }
  for (auto& p : N.patches) out[p.layer].push_back({p.r, n, DShape::PATCH, -1});
}

void collectRoutes(const Db& db, LayerShapes& out) {
  out.s.assign(db.tech.layers.size(), {});
  for (size_t n = 0; n < db.nets.size(); n++) if (!db.nets[n].dead) netShapes(db, (int)n, out.s);
  out.index(db);
}

const char* drcKindName(DrcViolation::Kind k) {
  static const char* n[] = {"short", "spacing", "notch", "cut spacing", "minimum area", "outside the die", "minimum width", "enclosed area"};
  return n[k];
}

// True when the union of the boxes contains r.
bool coveredBy(const Rect& r, const std::vector<Rect>& c) {
  if (r.w() <= 0 || r.h() <= 0) return true;
  std::vector<int> ys = {r.ly, r.hy};
  for (auto& q : c) { if (q.ly > r.ly && q.ly < r.hy) ys.push_back(q.ly); if (q.hy > r.ly && q.hy < r.hy) ys.push_back(q.hy); }
  std::sort(ys.begin(), ys.end());
  ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
  std::vector<std::pair<int, int>> iv;
  for (size_t i = 0; i + 1 < ys.size(); i++) {
    iv.clear();
    for (auto& q : c) if (q.ly <= ys[i] && q.hy >= ys[i + 1]) iv.emplace_back(q.lx, q.hx);
    std::sort(iv.begin(), iv.end());
    int x = r.lx;
    for (auto& v : iv) { if (v.first > x) break; x = std::max(x, v.second); }
    if (x < r.hx) return false;
  }
  return true;
}

// The open area between two boxes that do not touch.
static Rect gapBox(const Rect& a, const Rect& b) {
  Rect g;
  if (a.hx <= b.lx) { g.lx = a.hx; g.hx = b.lx; } else if (b.hx <= a.lx) { g.lx = b.hx; g.hx = a.lx; } else { g.lx = std::max(a.lx, b.lx); g.hx = std::min(a.hx, b.hx); }
  if (a.hy <= b.ly) { g.ly = a.hy; g.hy = b.ly; } else if (b.hy <= a.ly) { g.ly = b.hy; g.hy = a.ly; } else { g.ly = std::max(a.ly, b.ly); g.hy = std::min(a.hy, b.hy); }
  return g;
}

void findNecks(const std::vector<Rect>& v, int mw, std::vector<Rect>& out) {
  size_t n = v.size();
  if (n < 2) return;
  std::vector<int> o(n);
  for (size_t i = 0; i < n; i++) o[i] = (int)i;
  std::sort(o.begin(), o.end(), [&](int a, int b) { return v[a].lx < v[b].lx; });
  std::vector<std::vector<int>> nb(n);
  for (size_t i = 0; i < n; i++)
    for (size_t j = i + 1; j < n && v[o[j]].lx <= v[o[i]].hx; j++) if (v[o[i]].touches(v[o[j]])) { nb[o[i]].push_back(o[j]); nb[o[j]].push_back(o[i]); }
  // Inner corners: points on the outline where exactly one quadrant is open.
  // Quadrants: 0 lower left, 1 lower right, 2 upper left, 3 upper right.
  struct C { int x, y, q; bool operator<(const C& b) const { return x != b.x ? x < b.x : y != b.y ? y < b.y : q < b.q; } bool operator==(const C& b) const { return x == b.x && y == b.y && q == b.q; } };
  std::vector<C> c;
  auto corner = [&](int i, int x, int y) {
    int open = 0;
    for (int q = 0; q < 4; q++) {
      Rect t(q & 1 ? x : x - 1, q & 2 ? y : y - 1, q & 1 ? x + 1 : x, q & 2 ? y + 1 : y);
      bool in = v[i].contains(t);
      for (int k : nb[i]) if (in) break; else in = v[k].contains(t);
      if (!in) open |= 1 << q;
    }
    for (int q = 0; q < 4; q++) if (open == 1 << q) c.push_back({x, y, q});
    if (open == 9 || open == 6) { c.push_back({x, y, open == 9 ? 0 : 1}); c.push_back({x, y, open == 9 ? 3 : 2}); }  // contact in one point
  };
  for (size_t i = 0; i < n; i++)
    for (int j : nb[i]) {
      // Corners made of a vertical edge of i and a horizontal edge of j.
      const Rect &a = v[i], &b = v[j];
      for (int x : {a.lx, a.hx}) if (x >= b.lx && x <= b.hx) for (int y : {b.ly, b.hy}) if (y >= a.ly && y <= a.hy) corner((int)i, x, y);
    }
  std::sort(c.begin(), c.end());
  c.erase(std::unique(c.begin(), c.end()), c.end());
  for (size_t i = 0; i < c.size(); i++)
    for (size_t j = i; j < c.size() && c[j].x - c[i].x < mw; j++) {
      const C &a = c[i], &b = c[j];
      if (a.q + b.q != 3) continue;
      // The left corner is open to the left, the right one to the right, with metal in between.
      const C &l = a.q & 1 ? b : a, &r = a.q & 1 ? a : b;
      if (l.x > r.x || (l.q == 0 ? l.y > r.y : l.y < r.y)) continue;
      double dx = r.x - l.x, dy = r.y - l.y;
      if (dx * dx + dy * dy < (double)mw * mw) out.push_back(Rect(l.x, std::min(l.y, r.y), r.x, std::max(l.y, r.y)));
    }
}

void findHoles(const std::vector<Rect>& v, int64_t minArea, std::vector<std::vector<Rect>>& out) {
  if (v.size() < 4) return;
  std::vector<int> ys;
  for (auto& r : v) { ys.push_back(r.ly); ys.push_back(r.hy); }
  std::sort(ys.begin(), ys.end());
  ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
  // Free intervals between metal, slab by slab. Number 0 stands for the outside.
  std::vector<Rect> f = {Rect()};
  std::vector<int> uf = {0};
  auto find = [&](int x) { while (uf[x] != x) x = uf[x] = uf[uf[x]]; return x; };
  std::vector<const Rect*> o;
  for (auto& r : v) o.push_back(&r);
  std::sort(o.begin(), o.end(), [](const Rect* a, const Rect* b) { return a->lx < b->lx; });
  size_t p0 = 1, p1 = 1;  // intervals of the slab below
  int lo = 0, hi = -1;    // extent of its metal, empty at the start
  for (size_t i = 0; i + 1 < ys.size(); i++) {
    size_t c0 = f.size();
    int a = INT32_MAX, x = INT32_MIN;
    for (auto* r : o) {
      if (r->ly > ys[i] || r->hy < ys[i + 1]) continue;
      if (a == INT32_MAX) a = r->lx;
      else if (r->lx > x) { f.push_back(Rect(x, ys[i], r->lx, ys[i + 1])); uf.push_back((int)uf.size()); }
      x = std::max(x, r->hx);
    }
    size_t c1 = f.size();
    for (size_t k = c0; k < c1; k++) {
      if (lo > hi || f[k].lx < lo || f[k].hx > hi) uf[find((int)k)] = find(0);
      for (size_t m = p0; m < p1; m++) if (f[m].lx < f[k].hx && f[k].lx < f[m].hx) uf[find((int)k)] = find((int)m);
    }
    for (size_t m = p0; m < p1; m++) if (a == INT32_MAX || f[m].lx < a || f[m].hx > x) uf[find((int)m)] = find(0);
    p0 = c0; p1 = c1;
    if (a == INT32_MAX) { lo = 0; hi = -1; } else { lo = a; hi = x; }
  }
  for (size_t m = p0; m < p1; m++) uf[find((int)m)] = find(0);
  std::vector<std::pair<int, int>> g;
  for (size_t k = 1; k < f.size(); k++) if (find((int)k) != find(0)) g.emplace_back(find((int)k), (int)k);
  std::sort(g.begin(), g.end());
  for (size_t i = 0; i < g.size();) {
    std::vector<Rect> h;
    int64_t ar = 0;
    size_t j = i;
    for (; j < g.size() && g[j].first == g[i].first; j++) { h.push_back(f[g[j].second]); ar += h.back().area(); }
    if (ar < minArea) out.push_back(std::move(h));
    i = j;
  }
}

void checkDrc(const Db& db, const LayerShapes& F, const LayerShapes& R, std::vector<DrcViolation>& out, const std::vector<char>* sel) {
  const Tech& T = db.tech;
  std::vector<std::vector<DrcViolation>> part(threadCount() + 1);
  for (size_t li = 0; li < T.layers.size(); li++) {
    const Layer& L = T.layers[li];
    const auto& S = R.s[li];
    if (S.empty()) continue;
    bool cut = L.isCut();
    int maxSp = cut ? std::max(L.spacing, L.cutAdjSpacing) : L.maxSpacing();
    // Wide-metal spacing only matters next to wide shapes; routes themselves are narrow.
    int sp0 = L.spacing > 0 ? L.spacing : L.spacingFor(L.width, 0);
    parallelDynamic((int)S.size(), [&](int i, int th) {
      auto& V = part[th];
      const DShape& a = S[i];
      if (sel && a.net >= 0 && !(*sel)[a.net]) {
        // Still needed as the partner of a selected net; those pairs are found from the other side.
        return;
      }
      if (!db.die.contains(a.r)) V.push_back({DrcViolation::OFF_DIE, (int)li, a.r, a.net, -1});
      int inPin = -1;  // metal that lies completely inside an own pin adds nothing
      auto inside = [&] {
        if (inPin < 0) {
          std::vector<Rect> c;
          F.idx[li].query(a.r, [&](int k) { const DShape& q = F.s[li][k]; if (q.net == a.net) c.push_back(q.r); });
          inPin = coveredBy(a.r, c);
        }
        return inPin == 1;
      };
      auto pair = [&](const DShape& b, bool fixed) {
        int dx = gapX(a.r, b.r), dy = gapY(a.r, b.r);
        if (a.net == b.net) {
          if (dx == 0 && dy == 0) {
            // Overlapping cuts that are not the same cut.
            if (cut && !(a.r == b.r) && a.r.overlaps(b.r)) V.push_back({DrcViolation::CUT_SPACING, (int)li, a.r.intersect(b.r), a.net, b.net});
            return;
          }
          double d2 = (double)dx * dx + (double)dy * dy;
          if (d2 >= (double)sp0 * sp0) return;
          if (cut) { V.push_back({DrcViolation::CUT_SPACING, (int)li, gapBox(a.r, b.r), a.net, b.net}); return; }
          if (fixed && inside()) return;
          Rect g = gapBox(a.r, b.r);
          std::vector<Rect> c;
          auto add = [&](const DShape& q) { if (q.net == a.net) c.push_back(q.r); };
          R.idx[li].query(g, [&](int k) { add(S[k]); });
          F.idx[li].query(g, [&](int k) { add(F.s[li][k]); });
          if (!coveredBy(g, c)) V.push_back({DrcViolation::NOTCH, (int)li, g, a.net, b.net});
          return;
        }
        if (dx == 0 && dy == 0) {
          if (fixed && inside()) return;
          V.push_back({DrcViolation::SHORT, (int)li, a.r.intersect(b.r), a.net, b.net});
          return;
        }
        int s;
        if (cut) s = L.spacing;
        else {
          int prl = dx == 0 ? std::min(a.r.hx, b.r.hx) - std::max(a.r.lx, b.r.lx) : dy == 0 ? std::min(a.r.hy, b.r.hy) - std::max(a.r.ly, b.r.ly) : -1;
          s = L.spacingFor(std::max(a.ruleWidth(), b.ruleWidth()), prl);
        }
        if ((double)dx * dx + (double)dy * dy >= (double)s * s) return;
        if (fixed && inside()) return;
        V.push_back({cut ? DrcViolation::CUT_SPACING : DrcViolation::SPACING, (int)li, gapBox(a.r, b.r), a.net, b.net});
      };
      Rect q = a.r.bloat(maxSp);
      R.idx[li].query(q, [&](int k) {
        if (k == i) return;
        const DShape& b = S[k];
        // Every pair once; a pair with one selected net is seen from that net only.
        bool other = !sel || b.net < 0 || (*sel)[b.net];
        if (other && k < i) return;
        pair(b, false);
      });
      F.idx[li].query(q, [&](int k) { pair(F.s[li][k], true); });
    }, 256);
  }
  // Minimum area, width and enclosed area of the metal of each net.
  std::vector<int> layers;
  for (int l = 1; l <= T.numRouting(); l++) layers.push_back(T.routing[l]);
  parallelDynamic((int)db.nets.size(), [&](int n, int th) {
      const Net& N = db.nets[n];
      if (N.dead || (sel && !(*sel)[n]) || (N.vias.empty() && N.wires.empty())) return;
      std::vector<std::vector<DShape>> pl(T.layers.size());
      netShapes(db, n, pl);
      for (int l : layers) {
        auto& v = pl[l];
        if (v.empty()) continue;
        size_t own = v.size();
        for (size_t i = 0; i < own; i++) { const Rect r = v[i].r.bloat(2 * T.layers[l].pitch()); F.idx[l].query(r, [&](int k) { const DShape& q = F.s[l][k]; if (q.net == n) v.push_back(q); }); }
        std::vector<int> uf(v.size());
        for (size_t i = 0; i < uf.size(); i++) uf[i] = (int)i;
        auto find = [&](int x) { while (uf[x] != x) x = uf[x] = uf[uf[x]]; return x; };
        std::vector<int> ord(uf);
        std::sort(ord.begin(), ord.end(), [&](int a, int b) { return v[a].r.lx < v[b].r.lx; });
        for (size_t i = 0; i < ord.size(); i++)
          for (size_t j = i + 1; j < ord.size() && v[ord[j]].r.lx <= v[ord[i]].r.hx; j++) if (v[ord[i]].r.touches(v[ord[j]].r)) uf[find(ord[i])] = find(ord[j]);
        std::vector<std::pair<int, int>> grp;
        for (size_t i = 0; i < v.size(); i++) grp.emplace_back(find((int)i), (int)i);
        std::sort(grp.begin(), grp.end());
        for (size_t i = 0; i < grp.size();) {
          size_t j = i;
          std::vector<Rect> rs;
          Rect box = Rect::empty();
          int64_t one = 0;
          bool own = false;
          for (; j < grp.size() && grp[j].first == grp[i].first; j++) {
            const DShape& q = v[grp[j].second];
            const Rect& r = q.r;
            if (q.kind == DShape::FIXED && q.obj >= 0 && q.obj < 1000000000) one = T.layers[l].minArea;  // the cell layout is larger than its LEF pin
            if (q.kind != DShape::FIXED) own = true;
            rs.push_back(r); box.merge(r);
            one = std::max(one, r.area());
          }
          if (own && rs.size() > 1) {
            std::vector<Rect> nk;
            findNecks(rs, T.layers[l].minWidth > 0 ? T.layers[l].minWidth : T.layers[l].width, nk);
            std::vector<std::vector<Rect>> hs;
            if (T.layers[l].minEnclosedArea > 0) findHoles(rs, T.layers[l].minEnclosedArea, hs);
            if (!nk.empty() || !hs.empty()) {
              // Metal that a pin covers completely does not change the layout of the cell.
              std::vector<Rect> pin, add;
              for (size_t k = i; k < j; k++) if (v[grp[k].second].kind == DShape::FIXED) pin.push_back(v[grp[k].second].r);
              for (size_t k = i; k < j; k++) if (v[grp[k].second].kind != DShape::FIXED && !coveredBy(v[grp[k].second].r, pin)) add.push_back(v[grp[k].second].r);
              auto ours = [&](const Rect& q) { for (auto& r : add) if (r.touches(q)) return true; return false; };
              for (auto& q : nk) if (ours(q)) part[th].push_back({DrcViolation::MIN_WIDTH, l, q, n, -1});
              for (auto& h : hs) for (auto& q : h) if (ours(q)) { part[th].push_back({DrcViolation::HOLE, l, h[0], n, -1}); break; }
            }
          }
          if (one < T.layers[l].minArea && unionArea(rs) < T.layers[l].minArea) part[th].push_back({DrcViolation::MIN_AREA, l, box, n, -1});
          i = j;
        }
      }
    }, 16);
  size_t base = out.size();
  for (auto& p : part) out.insert(out.end(), p.begin(), p.end());
  std::sort(out.begin() + base, out.end(), [](const DrcViolation& a, const DrcViolation& b) {
    if (a.layer != b.layer) return a.layer < b.layer;
    if (!(a.r == b.r)) return a.r < b.r;
    if (a.a != b.a) return a.a < b.a;
    return a.b < b.b;
  });
}

int checkConnectivity(const Db& db, std::vector<int>* open, bool verbose) {
  const Tech& T = db.tech;
  std::vector<char> bad(db.nets.size(), 0);
  parallelDynamic((int)db.nets.size(), [&](int n, int) {
    const Net& N = db.nets[n];
    if (N.dead || isPG(N.use) || N.pins.size() < 2) return;
    struct Item { int layer; Rect r; int node; };
    std::vector<Item> it;
    int nodes = 0;
    std::vector<LShape> ps;
    for (int p : N.pins) {
      ps.clear();
      db.pinShapes(p, ps);
      for (auto& s : ps) it.push_back({s.layer, s.r, nodes});
      nodes++;
    }
    int np = nodes;
    for (auto& w : N.wires) it.push_back({w.layer, w.rect(), nodes++});
    for (auto& v : N.vias) {
      const ViaDef& d = T.vias[v.via];
      it.push_back({d.bot, d.botBox.shift(v.p.x, v.p.y), nodes});
      it.push_back({d.top, d.topBox.shift(v.p.x, v.p.y), nodes});
      nodes++;
    }
    for (auto& p : N.patches) it.push_back({p.layer, p.r, nodes++});
    std::vector<int> uf(nodes);
    for (int i = 0; i < nodes; i++) uf[i] = i;
    auto find = [&](int x) { while (uf[x] != x) x = uf[x] = uf[uf[x]]; return x; };
    std::sort(it.begin(), it.end(), [](const Item& a, const Item& b) { return a.layer != b.layer ? a.layer < b.layer : a.r.lx < b.r.lx; });
    for (size_t i = 0; i < it.size(); i++)
      for (size_t j = i + 1; j < it.size() && it[j].layer == it[i].layer && it[j].r.lx <= it[i].r.hx; j++) if (it[i].r.touches(it[j].r)) uf[find(it[i].node)] = find(it[j].node);
    for (int i = 1; i < np; i++) if (find(i) != find(0)) { bad[n] = 1; break; }
  }, 64);
  int c = 0;
  for (size_t n = 0; n < bad.size(); n++) if (bad[n]) { c++; if (open) open->push_back((int)n); if (verbose && c <= 10) warn("DRT", 30, "net %s is open", db.nets[n].name.c_str()); }
  return c;
}

}  // namespace hue

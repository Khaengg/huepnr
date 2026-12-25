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
  auto keep = [&](int l) { return T.layers[l].isRouting() || T.layers[l].isCut(); };
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat == PStat::NONE) continue;
    const Macro& m = db.mac(I);
    for (size_t t = 0; t < m.terms.size(); t++) {
      int net = I.pins.empty() || I.pins[t] < 0 ? -1 : db.pins[I.pins[t]].net;
      for (auto& s : m.terms[t].shapes) if (keep(s.layer)) out.s[s.layer].push_back({db.termRect(I, s.r), net, DShape::FIXED, (int)i});
    }
    for (auto& s : m.obs) if (keep(s.layer)) out.s[s.layer].push_back({db.termRect(I, s.r), -1, DShape::FIXED, (int)i});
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
  for (auto& b : db.rblocks) if (keep(b.layer)) out.s[b.layer].push_back({b.r, -1, DShape::FIXED, -1});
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
  static const char* n[] = {"short", "spacing", "notch", "cut spacing", "minimum area", "outside the die"};
  return n[k];
}

// Parts of r that are not covered by any of the boxes.
static bool covered(const Rect& r, const std::vector<Rect>& c) {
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
          inPin = covered(a.r, c);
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
          if (!covered(g, c)) V.push_back({DrcViolation::NOTCH, (int)li, g, a.net, b.net});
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
          s = L.spacingFor(std::max(a.r.minDim(), b.r.minDim()), prl);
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
  // Minimum area of connected pieces of metal.
  std::vector<int> layers;
  for (int l = 1; l <= T.numRouting(); l++) if (T.rl(l).minArea > 0) layers.push_back(T.routing[l]);
  if (!layers.empty())
    parallelDynamic((int)db.nets.size(), [&](int n, int th) {
      const Net& N = db.nets[n];
      if (N.dead || (sel && !(*sel)[n]) || (N.vias.empty() && N.wires.empty())) return;
      std::vector<std::vector<DShape>> pl(T.layers.size());
      netShapes(db, n, pl);
      for (int l : layers) {
        auto& v = pl[l];
        if (v.empty()) continue;
        size_t own = v.size();
        for (size_t i = 0; i < own; i++) F.idx[l].query(v[i].r, [&](int k) { const DShape& q = F.s[l][k]; if (q.net == n) v.push_back(q); });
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
          for (; j < grp.size() && grp[j].first == grp[i].first; j++) {
            const DShape& q = v[grp[j].second];
            const Rect& r = q.r;
            if (q.kind == DShape::FIXED && q.obj >= 0 && q.obj < 1000000000) one = T.layers[l].minArea;  // the cell layout is larger than its LEF pin
            rs.push_back(r); box.merge(r);
            one = std::max(one, r.area());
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

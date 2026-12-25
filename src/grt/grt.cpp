#include "grt/grt.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <queue>

#include "grt/steiner.h"
#include "util/log.h"
#include "util/parallel.h"

namespace hue {

// Demand above the capacity that is tolerated because it comes from via metal.
static const float kViaSlack = 0.5f;
static const float kBusy = 0.6f;  // share of the capacity from which a tile counts as busy

Rect GlobalRouter::tileRect(int x, int y) const {
  Rect r(org_.x + x * tile_, org_.y + y * tile_, org_.x + (x + 1) * tile_, org_.y + (y + 1) * tile_);
  if (x == nx_ - 1) r.hx = db_.die.hx;
  if (y == ny_ - 1) r.hy = db_.die.hy;
  return r;
}

void GlobalRouter::setup(const GrtOptions& o) {
  opt_ = o;
  const Tech& T = db_.tech;
  L_ = T.numRouting();
  if (L_ < 2) fail("GRT", 1, "the technology has fewer than two routing layers");
  if (opt_.minLevel <= 0) opt_.minLevel = std::min(2, L_ - 1);
  if (opt_.maxLevel <= 0 || opt_.maxLevel > L_) opt_.maxLevel = L_;
  if (opt_.clkMinLevel <= 0) opt_.clkMinLevel = opt_.minLevel;
  if (opt_.clkMaxLevel <= 0 || opt_.clkMaxLevel > L_) opt_.clkMaxLevel = opt_.maxLevel;
  if (opt_.maxLevel <= opt_.minLevel) fail("GRT", 2, "at least two routing layers are needed");
  if (db_.tracks.empty()) fail("GRT", 3, "make_tracks has to run before routing");
  org_ = Point(db_.die.lx, db_.die.ly);
  tile_ = opt_.tileTracks * T.rl(std::min(L_, opt_.minLevel + 1)).pitch();
  nx_ = std::max(1, db_.die.w() / tile_);
  ny_ = std::max(1, db_.die.h() / tile_);
  horiz_.assign(L_ + 1, 0);
  share_.assign(L_ + 1, 0);
  size_t n = (size_t)nx_ * ny_;
  cap_.assign(L_ + 1, std::vector<float>(n, 0));
  dem_.assign(L_ + 1, std::vector<float>(n, 0));
  hist_.assign(L_ + 1, std::vector<float>(n, 0));
  viaCost_ = 0.35f;
  overW_ = 1;
  // Blockages per level.
  std::vector<std::vector<Rect>> bl(L_ + 1);
  auto block = [&](int layer, const Rect& r) {
    const Layer& L = T.layers[layer];
    if (!L.isRouting() || L.level < opt_.minLevel || L.level > std::max(opt_.maxLevel, opt_.clkMaxLevel)) return;
    int sp = L.spacingFor(std::max(L.width, r.minDim()), r.maxDim());
    bl[L.level].push_back(r.bloat(sp + L.width / 2 - 1));
  };
  for (auto& N : db_.nets) {
    if (N.dead || !isPG(N.use)) continue;
    for (auto& s : N.swires) block(s.layer, s.r);
    for (auto& v : N.svias) {
      const ViaDef& d = T.vias[v.via];
      for (auto& r : d.botR) block(d.bot, r.shift(v.p.x, v.p.y));
      for (auto& r : d.topR) block(d.top, r.shift(v.p.x, v.p.y));
    }
  }
  for (auto& b : db_.rblocks) block(b.layer, b.r);
  for (auto& I : db_.insts) {
    if (I.dead || I.stat == PStat::NONE) continue;
    const Macro& m = db_.mac(I);
    for (auto& s : m.obs) if (T.layers[s.layer].isRouting() && T.layers[s.layer].level >= opt_.minLevel) block(s.layer, db_.termRect(I, s.r));
    for (auto& t : m.terms) for (auto& s : t.shapes) if (T.layers[s.layer].isRouting() && T.layers[s.layer].level >= opt_.minLevel && !isPG(t.use)) block(s.layer, db_.termRect(I, s.r));
  }
  for (int l = 1; l <= L_; l++) {
    const Layer& L = T.rl(l);
    horiz_[l] = L.horizontal;
    if (l < std::min(opt_.minLevel, opt_.clkMinLevel) || l > std::max(opt_.maxLevel, opt_.clkMaxLevel)) continue;
    const TrackGrid* tg = db_.prefTracks(T.routing[l]);
    if (!tg) fail("GRT", 4, "layer %s has no tracks", L.name.c_str());
    bool H = L.horizontal;
    std::vector<std::vector<std::pair<int, int>>> iv(tg->count);
    for (auto& r : bl[l]) {
      int lo = H ? r.ly : r.lx, hi = H ? r.hy : r.hx;
      int a = std::max(0, (int)std::ceil((double)(lo - tg->start) / tg->step)), b = std::min(tg->count - 1, (int)std::floor((double)(hi - tg->start) / tg->step));
      for (int k = a; k <= b; k++) iv[k].emplace_back(H ? r.lx : r.ly, H ? r.hx : r.hy);
    }
    double adj = L.adjust > 0 ? L.adjust : l == opt_.minLevel ? 0.3 : 0.15;
    share_[l] = (float)adj;
    int len = H ? nx_ : ny_;
    for (int k = 0; k < tg->count; k++) {
      int c = tg->start + k * tg->step, row = H ? ty(c) : tx(c);
      auto& v = iv[k];
      std::sort(v.begin(), v.end());
      std::vector<std::pair<int, int>> m;
      for (auto& q : v) if (!m.empty() && q.first <= m.back().second) m.back().second = std::max(m.back().second, q.second); else m.push_back(q);
      size_t j = 0;
      for (int e = 0; e + 1 < len; e++) {
        Rect ra = H ? tileRect(e, row) : tileRect(row, e), rb = H ? tileRect(e + 1, row) : tileRect(row, e + 1);
        int a = H ? ra.center().x : ra.center().y, b = H ? rb.center().x : rb.center().y;
        while (j < m.size() && m[j].second <= a) j++;
        double cov = 0;
        for (size_t q = j; q < m.size() && m[q].first < b; q++) cov += std::min(b, m[q].second) - std::max(a, m[q].first);
        double fr = 1 - cov / (b - a);
        if (fr > 0) cap_[l][H ? id(e, row) : id(row, e)] += (float)(fr * (1 - adj));
      }
    }
  }
  // Whole tracks: a layer with one or two tracks per tile would otherwise look overfull with one net.
  for (int l = 1; l <= L_; l++) for (float& c : cap_[l]) c = std::floor(c + 0.5f);
  routes_.assign(db_.nets.size(), {});
  addLocalDemand();
  if (opt_.verbose) {
    info("GRT", 5, "%d x %d tiles of %.2f um, signal layers %s to %s", nx_, ny_, db_.toUm(tile_), T.rl(opt_.minLevel).name.c_str(), T.rl(opt_.maxLevel).name.c_str());
  }
}

// Wires inside one tile never cross a tile edge, so the routes do not show them. They still fill
// tracks of the two lowest layers, which matters where many small cells sit together.
void GlobalRouter::addLocalDemand() {
  const float kStub = 0.03f;  // average way from a pin to the wire that leaves the tile, in tiles
  int lh = 0, lv = 0;
  for (int l = opt_.minLevel; l <= opt_.maxLevel; l++) { int& q = horiz_[l] ? lh : lv; if (!q) q = l; }
  auto add = [&](int l, int x, int y, double um) {
    float f = 0.5f * (float)(um / tile_);
    size_t e = id(x, y);
    dem_[l][e] += f;
    if (horiz_[l] ? x > 0 : y > 0) dem_[l][horiz_[l] ? e - 1 : e - nx_] += f;
  };
  std::vector<std::pair<size_t, Rect>> box;
  for (auto& N : db_.nets) {
    if (N.dead || isPG(N.use) || N.pins.size() < 2) continue;
    box.clear();
    for (int q : N.pins) {
      if (!db_.pinPlaced(q)) continue;
      Point c = db_.pinLoc(q);
      size_t t = id(tx(c.x), ty(c.y));
      size_t i = 0;
      while (i < box.size() && box[i].first != t) i++;
      if (i == box.size()) box.emplace_back(t, Rect(c.x, c.y, c.x, c.y)); else box[i].second.merge(c);
    }
    for (auto& b : box) {
      int x = (int)(b.first % nx_), y = (int)(b.first / nx_);
      double stub = box.size() > 1 ? kStub * tile_ : 0;
      add(lh, x, y, b.second.w() + stub);
      add(lv, x, y, b.second.h() + stub);
    }
  }
}

float GlobalRouter::edgeCost(int l, size_t e) const {
  float c = cap_[l][e], d = dem_[l][e];
  if (c < 0.5f) return 40.f * (float)overW_ + hist_[l][e] + 10 * d;
  float x = c + kViaSlack - (d + 1);  // tracks left after adding this wire
  float over = x > 5 ? 0.f : 1.f / (1.f + std::exp(2.5f * x + 1.f));
  float lin = x < 0 ? -x : 0.f;
  // The detailed router needs room to swap tracks, so wires avoid busy tiles before they are full.
  float busy = (d + 1) / (c + kViaSlack) - kBusy;
  if (busy > 0) lin += 0.5f * busy * busy / ((1 - kBusy) * (1 - kBusy)) * softW_ / (float)overW_;
  return 1.f + (float)overW_ * (3.f * over + 3.f * lin) + (x < 0.5f ? hist_[l][e] : 0.3f * hist_[l][e]);
}
float GlobalRouter::wireCost(int l, int x1, int y1, int x2, int y2) const {
  float s = 0;
  if (horiz_[l]) { for (int x = std::min(x1, x2); x < std::max(x1, x2); x++) s += edgeCost(l, id(x, y1)); }
  else for (int y = std::min(y1, y2); y < std::max(y1, y2); y++) s += edgeCost(l, id(x1, y));
  return s;
}

void GlobalRouter::addRoute(const Route& r, float s) {
  const Tech& T = db_.tech;
  for (auto& g : r.segs) {
    if (g.l1 == g.l2) {
      int l = g.l1;
      if (horiz_[l]) for (int x = std::min(g.x1, g.x2); x < std::max(g.x1, g.x2); x++) dem_[l][id(x, g.y1)] += s;
      else for (int y = std::min(g.y1, g.y2); y < std::max(g.y1, g.y2); y++) dem_[l][id(g.x1, y)] += s;
    } else {
      for (int l = std::max<int>(std::min(g.l1, g.l2), opt_.minLevel); l <= std::max(g.l1, g.l2); l++) {
        const Layer& L = T.rl(l);
        // Metal needed to land a via, as a share of one track over one tile.
        float len = (float)std::max<double>(2.0 * L.width, L.minArea > 0 ? (double)L.minArea / L.width : 0) + L.spacing;
        float f = 0.5f * len / tile_ * s;
        if (l == g.l1 || l == g.l2) f *= 0.3f;  // a wire normally continues from the ends of a stack
        size_t e = id(g.x1, g.y1);
        dem_[l][e] += f;
        if (horiz_[l] ? g.x1 > 0 : g.y1 > 0) dem_[l][horiz_[l] ? e - 1 : e - nx_] += f;
      }
    }
  }
}

bool GlobalRouter::collect(int net, std::vector<Pt>& p, int& lo, int& hi) const {
  const Net& N = db_.nets[net];
  bool ck = N.use == Use::CLOCK;
  lo = ck ? opt_.clkMinLevel : opt_.minLevel;
  hi = ck ? opt_.clkMaxLevel : opt_.maxLevel;
  p.clear();
  if (N.dead || isPG(N.use) || N.pins.size() < 2) return false;
  int drv = db_.netDriver(net);
  if (drv < 0 && N.use != Use::TIEOFF) return false;
  for (int q : N.pins) {
    if (!db_.pinPlaced(q)) return false;
    Point c = db_.pinLoc(q);
    int lv = 99;
    const Pin& P = db_.pins[q];
    if (P.inst < 0) lv = db_.tech.layers[db_.ports[P.term].layer].level;
    else for (auto& s : db_.macOf(P.inst).terms[P.term].shapes) if (db_.tech.layers[s.layer].isRouting()) lv = std::min(lv, db_.tech.layers[s.layer].level);
    if (lv == 99) lv = 1;
    Pt t{tx(c.x), ty(c.y), lv, lv};
    bool dup = false;
    for (auto& o : p) if (o.x == t.x && o.y == t.y) { o.lo = std::min(o.lo, t.lo); o.hi = std::max(o.hi, t.hi); dup = true; break; }
    if (dup) continue;
    p.push_back(t);
    if (q == drv && p.size() > 1) std::swap(p[0], p.back());
  }
  return true;
}

// Rebuild straight segments from unit edges, dropping duplicates.
static void normalize(GlobalRouter::Route& r, const std::vector<char>& horiz) {
  std::vector<std::array<int, 3>> w, v;  // wires: (l, line, pos), vias: (x, y, l)
  for (auto& g : r.segs) {
    if (g.l1 == g.l2) {
      if (horiz[g.l1]) for (int x = std::min(g.x1, g.x2); x < std::max(g.x1, g.x2); x++) w.push_back({g.l1, g.y1, x});
      else for (int y = std::min(g.y1, g.y2); y < std::max(g.y1, g.y2); y++) w.push_back({g.l1, g.x1, y});
    } else for (int l = std::min(g.l1, g.l2); l < std::max(g.l1, g.l2); l++) v.push_back({g.x1, g.y1, l});
  }
  for (auto* s : {&w, &v}) { std::sort(s->begin(), s->end()); s->erase(std::unique(s->begin(), s->end()), s->end()); }
  r.segs.clear();
  for (size_t i = 0; i < w.size();) {
    size_t j = i + 1;
    while (j < w.size() && w[j][0] == w[i][0] && w[j][1] == w[i][1] && w[j][2] == w[j - 1][2] + 1) j++;
    int l = w[i][0], a = w[i][2], b = w[j - 1][2] + 1, c = w[i][1];
    if (horiz[l]) r.segs.push_back({(int16_t)a, (int16_t)c, (int16_t)b, (int16_t)c, (int8_t)l, (int8_t)l});
    else r.segs.push_back({(int16_t)c, (int16_t)a, (int16_t)c, (int16_t)b, (int8_t)l, (int8_t)l});
    i = j;
  }
  for (size_t i = 0; i < v.size();) {
    size_t j = i + 1;
    while (j < v.size() && v[j][0] == v[i][0] && v[j][1] == v[i][1] && v[j][2] == v[j - 1][2] + 1) j++;
    r.segs.push_back({(int16_t)v[i][0], (int16_t)v[i][1], (int16_t)v[i][0], (int16_t)v[i][1], (int8_t)v[i][2], (int8_t)(v[j - 1][2] + 1)});
    i = j;
  }
}

void GlobalRouter::patternRoute(int net) {
  std::vector<Pt> p;
  int lo, hi;
  Route& R = routes_[net];
  R.segs.clear();
  R.ok = false;
  if (!collect(net, p, lo, hi)) return;
  R.ok = true;
  if (p.size() == 1) {
    int a = std::min(p[0].lo, lo), b = std::max(p[0].hi, std::min(hi, lo + 1));
    R.segs.push_back({(int16_t)p[0].x, (int16_t)p[0].y, (int16_t)p[0].x, (int16_t)p[0].y, (int8_t)a, (int8_t)b});
    addRoute(R, 1);
    return;
  }
  std::vector<Point> pts;
  for (auto& q : p) pts.emplace_back(q.x, q.y);
  SteinerTree S = steinerTree(pts);
  int n = (int)S.pts.size(), K = std::max(L_, 1) + 1;
  const float INF = 1e18f;
  struct Ch { float c; int8_t l1, l2; int16_t bx, by, zx, zy; };  // arrival cost with the pattern used
  std::vector<float> cost((size_t)n * K, INF);
  std::vector<std::array<int8_t, 2>> range((size_t)n * K, {0, 0});
  std::vector<Ch> ch((size_t)n * K, {INF, 0, 0, -1, -1, -1, -1});
  std::vector<std::vector<int>> kids(n);
  std::vector<int> ord = S.topoOrder();
  for (int v = 0; v < n; v++) if (S.parent[v] >= 0) kids[S.parent[v]].push_back(v);
  std::vector<float> wa(K), wb(K), wc(K);
  for (size_t oi = ord.size(); oi-- > 0;) {
    int v = ord[oi];
    int pl = 99, ph = 0;
    if (v < (int)p.size()) { pl = p[v].lo; ph = p[v].hi; }
    // Children first (reverse topological order), each with its arrival costs.
    for (int a = 1; a <= L_; a++) {
      if (a > hi && a > ph) break;
      for (int b = a; b <= L_; b++) {
        if (b > hi && b > ph) break;
        if (pl < a || ph > b) continue;
        float c = viaCost_ * (b - a);
        for (int k : kids[v]) {
          float m = INF;
          for (int l = std::max(a, lo); l <= std::min(b, hi); l++) m = std::min(m, ch[(size_t)k * K + l].c);
          c += m;
          if (c >= INF) break;
        }
        if (c >= INF) continue;
        for (int l = std::max(a, lo); l <= std::min(b, hi); l++) if (c < cost[(size_t)v * K + l]) { cost[(size_t)v * K + l] = c; range[(size_t)v * K + l] = {(int8_t)a, (int8_t)b}; }
      }
    }
    int u = S.parent[v];
    if (u < 0) continue;
    Point A = S.pts[v], B = S.pts[u];
    float* cv = &cost[(size_t)v * K];
    Ch* cu = &ch[(size_t)v * K];
    if (A == B) { for (int l = lo; l <= hi; l++) cu[l] = {cv[l], (int8_t)l, (int8_t)l, -1, -1, -1, -1}; continue; }
    if (A.x == B.x || A.y == B.y) {
      bool H = A.y == B.y;
      for (int l = lo; l <= hi; l++) if ((bool)horiz_[l] == H && cv[l] < INF) cu[l] = {cv[l] + wireCost(l, A.x, A.y, B.x, B.y), (int8_t)l, (int8_t)l, -1, -1, -1, -1};
      continue;
    }
    for (int k = 0; k < 2; k++) {  // bend at (B.x, A.y) or (A.x, B.y)
      Point M = k ? Point(A.x, B.y) : Point(B.x, A.y);
      bool H1 = k == 0;
      for (int l = lo; l <= hi; l++) {
        wa[l] = (bool)horiz_[l] == H1 ? wireCost(l, A.x, A.y, M.x, M.y) : INF;
        wb[l] = (bool)horiz_[l] != H1 ? wireCost(l, M.x, M.y, B.x, B.y) : INF;
      }
      for (int l1 = lo; l1 <= hi; l1++) {
        if (wa[l1] >= INF || cv[l1] >= INF) continue;
        for (int l2 = lo; l2 <= hi; l2++) {
          if (wb[l2] >= INF) continue;
          float c = cv[l1] + wa[l1] + wb[l2] + viaCost_ * std::abs(l1 - l2);
          if (c < cu[l2].c) cu[l2] = {c, (int8_t)l1, (int8_t)l2, (int16_t)M.x, (int16_t)M.y, -1, -1};
        }
      }
      // Z shapes with the middle piece at a few positions.
      int d = H1 ? std::abs(B.x - A.x) : std::abs(B.y - A.y);
      if (d < 2) continue;
      int cnt = std::min(3, d - 1);
      for (int q = 1; q <= cnt; q++) {
        int off = (int)((int64_t)d * q / (cnt + 1));
        if (off <= 0 || off >= d) continue;
        Point m1 = H1 ? Point(A.x + (B.x > A.x ? off : -off), A.y) : Point(A.x, A.y + (B.y > A.y ? off : -off));
        Point m2 = H1 ? Point(m1.x, B.y) : Point(B.x, m1.y);
        for (int l = lo; l <= hi; l++) {
          wa[l] = wb[l] = wc[l] = INF;
          if ((bool)horiz_[l] == H1) { wa[l] = wireCost(l, A.x, A.y, m1.x, m1.y); wc[l] = wireCost(l, m2.x, m2.y, B.x, B.y); }
          else wb[l] = wireCost(l, m1.x, m1.y, m2.x, m2.y);
        }
        for (int l1 = lo; l1 <= hi; l1++) {
          if (wa[l1] >= INF || cv[l1] >= INF) continue;
          for (int l2 = lo; l2 <= hi; l2++) {
            if (wb[l2] >= INF) continue;
            float c = cv[l1] + wa[l1] + wb[l2] + wc[l1] + 2 * viaCost_ * std::abs(l1 - l2);
            if (c < cu[l1].c) cu[l1] = {c, (int8_t)l1, (int8_t)l2, (int16_t)m1.x, (int16_t)m1.y, (int16_t)m2.x, (int16_t)m2.y};
          }
        }
      }
    }
  }
  // Trace back from the root.
  int best = -1;
  for (int l = lo; l <= hi; l++) if (cost[l] < INF && (best < 0 || cost[l] < cost[best])) best = l;
  if (best < 0) { R.ok = false; mazeRoute(net, 6); return; }
  std::vector<std::pair<int, int>> st = {{0, best}};
  auto wire = [&](int l, Point a, Point b) { if (!(a == b)) R.segs.push_back({(int16_t)a.x, (int16_t)a.y, (int16_t)b.x, (int16_t)b.y, (int8_t)l, (int8_t)l}); };
  auto via = [&](Point a, int l1, int l2) { if (l1 != l2) R.segs.push_back({(int16_t)a.x, (int16_t)a.y, (int16_t)a.x, (int16_t)a.y, (int8_t)std::min(l1, l2), (int8_t)std::max(l1, l2)}); };
  while (!st.empty()) {
    auto [v, l] = st.back();
    st.pop_back();
    auto rg = range[(size_t)v * K + l];
    via(S.pts[v], rg[0], rg[1]);
    for (int k : kids[v]) {
      int bl = -1;
      for (int q = std::max<int>(rg[0], lo); q <= std::min<int>(rg[1], hi); q++) if (ch[(size_t)k * K + q].c < INF && (bl < 0 || ch[(size_t)k * K + q].c < ch[(size_t)k * K + bl].c)) bl = q;
      const Ch& c = ch[(size_t)k * K + bl];
      Point A = S.pts[k], B = S.pts[v];
      if (c.bx < 0) { wire(c.l1, A, B); st.emplace_back(k, c.l1); continue; }
      Point M(c.bx, c.by);
      if (c.zx < 0) { wire(c.l1, A, M); via(M, c.l1, c.l2); wire(c.l2, M, B); }
      else { Point Z(c.zx, c.zy); wire(c.l1, A, M); via(M, c.l1, c.l2); wire(c.l2, M, Z); via(Z, c.l1, c.l2); wire(c.l1, Z, B); }
      st.emplace_back(k, c.l1);
    }
  }
  normalize(R, horiz_);
  addRoute(R, 1);
}

bool GlobalRouter::mazeRoute(int net, int margin) {
  std::vector<Pt> p;
  int lo, hi;
  Route& R = routes_[net];
  R.segs.clear();
  R.ok = false;
  if (!collect(net, p, lo, hi)) return false;
  Rect box = Rect::empty();
  for (auto& q : p) box.merge(Point(q.x, q.y));
  box = Rect(std::max(0, box.lx - margin), std::max(0, box.ly - margin), std::min(nx_ - 1, box.hx + margin), std::min(ny_ - 1, box.hy + margin));
  size_t N = (size_t)(L_ + 1) * nx_ * ny_;
  if (stamp_.size() != N) { stamp_.assign(N, 0); cost_.assign(N, 0); prev_.assign(N, -1); curStamp_ = 0; }
  auto nid = [&](int l, int x, int y) { return (int)(((size_t)l * ny_ + y) * nx_ + x); };
  // A pin is reached on the routing layer closest to its own layer.
  auto access = [&](const Pt& q) { return q.hi < lo ? lo : std::min(q.lo < lo ? lo : q.lo, hi); };
  std::vector<int> tree = {nid(access(p[0]), p[0].x, p[0].y)};
  std::map<int, int> target;
  for (size_t i = 1; i < p.size(); i++) target[nid(access(p[i]), p[i].x, p[i].y)] = (int)i;
  target.erase(tree[0]);
  std::vector<int> pathNodes;
  while (!target.empty()) {
    if (++curStamp_ == 0) { std::fill(stamp_.begin(), stamp_.end(), 0); curStamp_ = 1; }
    using E = std::pair<float, int>;
    std::priority_queue<E, std::vector<E>, std::greater<E>> pq;
    Rect tb = Rect::empty();
    for (auto& t : target) { int xy = t.first % (nx_ * ny_); tb.merge(Point(xy % nx_, xy / nx_)); }
    auto h = [&](int x, int y) { return (float)(std::max({0, tb.lx - x, x - tb.hx}) + std::max({0, tb.ly - y, y - tb.hy})); };
    for (int t : tree) {
      int xy = t % (nx_ * ny_);
      stamp_[t] = curStamp_; cost_[t] = 0; prev_[t] = -1;
      pq.push({h(xy % nx_, xy / nx_), t});
    }
    int found = -1;
    while (!pq.empty()) {
      auto [f, u] = pq.top();
      pq.pop();
      int l = u / (nx_ * ny_), xy = u % (nx_ * ny_), x = xy % nx_, y = xy / nx_;
      float g = cost_[u];
      if (f > g + h(x, y) + 1e-3f) continue;
      if (target.count(u)) { found = u; break; }
      auto relax = [&](int v, float c, int vx, int vy) {
        float ng = g + c;
        if (stamp_[v] == curStamp_ && cost_[v] <= ng) return;
        stamp_[v] = curStamp_; cost_[v] = ng; prev_[v] = u;
        pq.push({ng + h(vx, vy), v});
      };
      if (horiz_[l]) {
        if (x < box.hx) relax(u + 1, edgeCost(l, id(x, y)), x + 1, y);
        if (x > box.lx) relax(u - 1, edgeCost(l, id(x - 1, y)), x - 1, y);
      } else {
        if (y < box.hy) relax(u + nx_, edgeCost(l, id(x, y)), x, y + 1);
        if (y > box.ly) relax(u - nx_, edgeCost(l, id(x, y - 1)), x, y - 1);
      }
      if (l < hi) relax(u + nx_ * ny_, viaCost_, x, y);
      if (l > lo) relax(u - nx_ * ny_, viaCost_, x, y);
    }
    if (found < 0) return false;
    target.erase(found);
    for (int v = found; prev_[v] >= 0; v = prev_[v]) {
      int a = v, b = prev_[v], la = a / (nx_ * ny_), lb = b / (nx_ * ny_), xa = a % (nx_ * ny_), xb = b % (nx_ * ny_);
      R.segs.push_back({(int16_t)(xa % nx_), (int16_t)(xa / nx_), (int16_t)(xb % nx_), (int16_t)(xb / nx_), (int8_t)std::min(la, lb), (int8_t)std::max(la, lb)});
      tree.push_back(v);
    }
  }
  for (auto& q : p) {
    int a = access(q), l1 = std::min(a, q.lo), l2 = std::max(a, q.hi);
    if (l1 != l2) R.segs.push_back({(int16_t)q.x, (int16_t)q.y, (int16_t)q.x, (int16_t)q.y, (int8_t)l1, (int8_t)l2});
  }
  if (p.size() == 1) R.segs.push_back({(int16_t)p[0].x, (int16_t)p[0].y, (int16_t)p[0].x, (int16_t)p[0].y, (int8_t)std::min(p[0].lo, lo), (int8_t)std::max(p[0].hi, std::min(hi, lo + 1))});
  normalize(R, horiz_);
  R.ok = true;
  addRoute(R, 1);
  return true;
}

bool GlobalRouter::overfull(int net) const {
  for (auto& g : routes_[net].segs) {
    if (g.l1 != g.l2) continue;
    int l = g.l1;
    if (horiz_[l]) { for (int x = std::min(g.x1, g.x2); x < std::max(g.x1, g.x2); x++) if (dem_[l][id(x, g.y1)] > cap_[l][id(x, g.y1)] + kViaSlack) return true; }
    else for (int y = std::min(g.y1, g.y2); y < std::max(g.y1, g.y2); y++) if (dem_[l][id(g.x1, y)] > cap_[l][id(g.x1, y)] + kViaSlack) return true;
  }
  return false;
}

void GlobalRouter::ripUp(int net) {
  if (net >= (int)routes_.size()) return;
  addRoute(routes_[net], -1);
  routes_[net] = Route();
}

double GlobalRouter::totalOverflow() const {
  double s = 0;
  for (int l = 1; l <= L_; l++) for (size_t e = 0; e < dem_[l].size(); e++) s += std::max(0.f, dem_[l][e] - cap_[l][e] - kViaSlack);
  return s;
}
int GlobalRouter::overflowEdges() const {
  int s = 0;
  for (int l = opt_.minLevel; l <= L_; l++) for (size_t e = 0; e < dem_[l].size(); e++) s += dem_[l][e] > cap_[l][e] + kViaSlack;
  return s;
}

void GlobalRouter::routeAll() {
  std::vector<int> v;
  for (size_t n = 0; n < db_.nets.size(); n++) if (!db_.nets[n].dead) v.push_back((int)n);
  routeNets(v);
}

void GlobalRouter::routeNets(const std::vector<int>& nets) {
  Timer tm;
  if (routes_.size() < db_.nets.size()) routes_.resize(db_.nets.size());
  std::vector<std::pair<int64_t, int>> ord;
  for (int n : nets) {
    if (!routes_[n].segs.empty()) ripUp(n);
    const Net& N = db_.nets[n];
    if (N.dead || isPG(N.use) || N.pins.size() < 2) continue;
    ord.emplace_back(db_.hpwl(n), n);
  }
  std::sort(ord.begin(), ord.end());
  int bad = 0;
  for (auto& o : ord) { patternRoute(o.second); if (!routes_[o.second].ok) bad++; }
  int it = 0;
  for (; it < opt_.iterations; it++) {
    std::vector<std::pair<int64_t, int>> rr;
    for (auto& o : ord) if (routes_[o.second].ok && overfull(o.second)) rr.push_back(o);
    if (rr.empty()) break;
    for (int l = opt_.minLevel; l <= L_; l++) for (size_t e = 0; e < dem_[l].size(); e++) if (dem_[l][e] > cap_[l][e] + kViaSlack) hist_[l][e] += 0.7f;
    overW_ = std::min(8.0, overW_ * 1.25);
    for (auto& o : rr) {
      if (!overfull(o.second)) continue;
      Route old = routes_[o.second];
      ripUp(o.second);
      if (!mazeRoute(o.second, std::min(24, 4 + 2 * it))) { routes_[o.second] = old; addRoute(old, 1); }
    }
  }
  if (bad) warn("GRT", 6, "%d nets could not be routed (unplaced pins or no driver)", bad);
  if (opt_.verbose) {
    int64_t wl = 0, vias = 0;
    for (auto& r : routes_) for (auto& g : r.segs) if (g.l1 == g.l2) wl += (int64_t)(std::abs(g.x1 - g.x2) + std::abs(g.y1 - g.y2)) * tile_; else vias += g.l2 - g.l1;
    info("GRT", 7, "routed %d nets, %d reroute rounds, %d overfull edges, total overflow %.1f, %.1fs", (int)ord.size(), it, overflowEdges(), totalOverflow(), tm.sec());
    info("GRT", 8, "global wire length %.1f um, %lld vias", db_.toUm(wl), (long long)vias);
    metric("grt_wirelength_um", db_.toUm(wl));
    metric("grt_overflow", totalOverflow());
  }
}

void GlobalRouter::report() const {
  const Tech& T = db_.tech;
  out("%-10s %-4s %12s %12s %8s %10s", "Layer", "Dir", "Capacity", "Demand", "Usage", "Overflow");
  double tc = 0, td = 0, to = 0;
  for (int l = opt_.minLevel; l <= L_; l++) {
    double c = 0, d = 0, o = 0;
    for (size_t e = 0; e < dem_[l].size(); e++) { c += cap_[l][e]; d += dem_[l][e]; o += std::max(0.f, dem_[l][e] - cap_[l][e] - kViaSlack); }
    out("%-10s %-4s %12.0f %12.0f %7.1f%% %10.1f", T.rl(l).name.c_str(), horiz_[l] ? "H" : "V", c, d, c > 0 ? 100 * d / c : 0, o);
    tc += c; td += d; to += o;
  }
  out("%-15s %12.0f %12.0f %7.1f%% %10.1f", "Total", tc, td, tc > 0 ? 100 * td / tc : 0, to);
}

// Detailed routing resolves a full tile when the tiles around it have room. What it cannot resolve is
// a whole neighbourhood in which more than about 60% of the bare tracks are taken.
void GlobalRouter::routabilityMap(std::vector<float>& r) const {
  const float kRoutable = 0.6f;
  const size_t n = (size_t)nx_ * ny_;
  std::vector<float> d[2], c[2];
  for (int h = 0; h < 2; h++) { d[h].assign(n, 0); c[h].assign(n, 0); }
  for (int l = opt_.minLevel; l <= opt_.maxLevel; l++) {
    int h = horiz_[l];
    float raw = 1.f / (1.f - share_[l]);
    for (size_t e = 0; e < n; e++) { d[h][e] += dem_[l][e]; c[h][e] += cap_[l][e] * raw; }
  }
  r.assign(n, 0);
  const int k = 1;
  for (int y = 0; y < ny_; y++) for (int x = 0; x < nx_; x++) {
    float D[2] = {0, 0}, C[2] = {0, 0};
    for (int b = std::max(0, y - k); b <= std::min(ny_ - 1, y + k); b++) for (int a = std::max(0, x - k); a <= std::min(nx_ - 1, x + k); a++)
      for (int h = 0; h < 2; h++) { D[h] += d[h][id(a, b)]; C[h] += c[h][id(a, b)]; }
    float all = (D[0] + D[1]) / std::max(1.f, C[0] + C[1]);
    float one = std::max(D[0] / std::max(1.f, C[0]), D[1] / std::max(1.f, C[1]));  // one direction alone may go higher
    r[id(x, y)] = std::max(all, 0.85f * one) / kRoutable;
  }
}

void GlobalRouter::writeMap(const std::string& file) const {
  FILE* f = fopen(file.c_str(), "w");
  if (!f) fail("GRT", 24, "cannot write %s", file.c_str());
  fprintf(f, "# x0 y0 x1 y1 (um) layer demand capacity (tracks)\n");
  for (int l = opt_.minLevel; l <= L_; l++)
    for (int y = 0; y < ny_; y++) for (int x = 0; x < nx_; x++) {
      Rect r = tileRect(x, y);
      fprintf(f, "%.3f %.3f %.3f %.3f %s %.1f %.0f\n", db_.toUm(r.lx), db_.toUm(r.ly), db_.toUm(r.hx), db_.toUm(r.hy), db_.tech.rl(l).name.c_str(), dem_[l][id(x, y)], cap_[l][id(x, y)]);
    }
  fclose(f);
}

void GlobalRouter::congestionMap(std::vector<float>& r) const {
  // Demand and capacity are summed per direction, which is what cell spreading can influence.
  r.assign((size_t)nx_ * ny_, 0);
  for (int y = 0; y < ny_; y++)
    for (int x = 0; x < nx_; x++) {
      float d[2] = {0, 0}, c[2] = {0, 0};
      for (int l = opt_.minLevel; l <= opt_.maxLevel; l++) {
        int h = horiz_[l];
        size_t e = id(x, y);
        d[h] += dem_[l][e]; c[h] += cap_[l][e];
        if (h ? x > 0 : y > 0) { size_t q = h ? e - 1 : e - nx_; d[h] += dem_[l][q]; c[h] += cap_[l][q]; }
      }
      float a = c[0] > 0 ? d[0] / c[0] : 0, b = c[1] > 0 ? d[1] / c[1] : 0;
      // The lowest two layers saturate first because of pin access.
      for (int l = opt_.minLevel; l <= std::min(opt_.minLevel + 1, opt_.maxLevel); l++) if (cap_[l][id(x, y)] > 0.5f) a = std::max(a, 0.9f * dem_[l][id(x, y)] / cap_[l][id(x, y)]);
      r[id(x, y)] = std::max(a, b);
    }
}

int64_t GlobalRouter::wireLength(int net) const {
  int64_t s = 0;
  if (net >= (int)routes_.size()) return 0;
  for (auto& g : routes_[net].segs) if (g.l1 == g.l2) s += (int64_t)(std::abs(g.x1 - g.x2) + std::abs(g.y1 - g.y2)) * tile_;
  return s;
}

bool GlobalRouter::buildRc(int net, RcTree& t) const {
  const Net& N = db_.nets[net];
  size_t np = N.pins.size();
  if (np < 2) return true;
  if (net >= (int)routes_.size() || !routes_[net].ok) return false;
  const Tech& T = db_.tech;
  std::vector<double> len(L_ + 1, 0);
  double tot = 0;
  int top = opt_.minLevel;
  for (auto& g : routes_[net].segs) {
    if (g.l1 != g.l2) continue;
    double d = std::abs(g.x1 - g.x2) + std::abs(g.y1 - g.y2);
    len[g.l1] += d;
    tot += d;
    top = std::max<int>(top, g.l1);
  }
  double r = 0, c = 0;
  if (tot > 0) {
    for (int l = 1; l <= L_; l++) if (len[l] > 0) { r += len[l] / tot * Parasitics::layerR(T.rl(l), T); c += len[l] / tot * Parasitics::layerC(T.rl(l), T); }
  } else {
    for (int l = opt_.minLevel; l <= std::min(L_, opt_.minLevel + 1); l++) { r += 0.5 * Parasitics::layerR(T.rl(l), T); c += 0.5 * Parasitics::layerC(T.rl(l), T); }
  }
  std::vector<Point> pts(np);
  int drv = db_.netDriver(net), di = 0;
  for (size_t i = 0; i < np; i++) { if (!db_.pinPlaced(N.pins[i])) return false; pts[i] = db_.pinLoc(N.pins[i]); if (N.pins[i] == drv) di = (int)i; }
  std::swap(pts[0], pts[di]);
  SteinerTree S = steinerTree(pts);
  double sl = (double)S.length(), k = 1;
  if (sl > 4.0 * tile_) k = std::max(1.0, std::min(3.0, tot * tile_ / sl));
  // Via stack resistance from the pin layer to the layers used most.
  double rv = 0;
  int typ = opt_.minLevel;
  double bl = 0;
  for (int l = 1; l <= L_; l++) if (len[l] > bl) { bl = len[l]; typ = l; }
  for (int l = 1; l < typ; l++) if (T.cuts[l] >= 0) rv += Parasitics::viaR(T.layers[T.cuts[l]]);
  double um = 1.0 / T.dbu;
  std::vector<int> ord = S.topoOrder(), nid(S.pts.size(), -1);
  int root = t.addNode(-1, 0, 0);
  int first = t.addNode(root, rv, 0);
  t.pinNode.assign(np, 0);
  for (int v : ord) {
    if (S.parent[v] < 0) { nid[v] = first; continue; }
    double L = manhattan(S.pts[v], S.pts[S.parent[v]]) * um * k;
    t.c[nid[S.parent[v]]] += (float)(L * c / 2);
    nid[v] = t.addNode(nid[S.parent[v]], L * r, L * c / 2);
  }
  for (size_t i = 0; i < np; i++) t.pinNode[i] = i == 0 ? root : t.addNode(nid[i], rv, 0);
  std::swap(t.pinNode[0], t.pinNode[di]);
  return true;
}

void GlobalRouter::fillGuides() {
  const Tech& T = db_.tech;
  for (size_t n = 0; n < db_.nets.size(); n++) {
    Net& N = db_.nets[n];
    N.guides.clear();
    if (n >= routes_.size()) continue;
    for (auto& g : routes_[n].segs) {
      Rect a = tileRect(std::min(g.x1, g.x2), std::min(g.y1, g.y2));
      a.merge(tileRect(std::max(g.x1, g.x2), std::max(g.y1, g.y2)));
      for (int l = g.l1; l <= g.l2; l++) N.guides.push_back({T.routing[l], a});
    }
    std::sort(N.guides.begin(), N.guides.end(), [](const Guide& a, const Guide& b) { return a.layer != b.layer ? a.layer < b.layer : a.r < b.r; });
    N.guides.erase(std::unique(N.guides.begin(), N.guides.end(), [](const Guide& a, const Guide& b) { return a.layer == b.layer && a.r == b.r; }), N.guides.end());
  }
}

}  // namespace hue

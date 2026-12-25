#include "dpl/dpl.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <random>

#include "util/log.h"
#include "util/parallel.h"

namespace hue {

namespace {

// Free row pieces in site units.
struct Seg {
  int row;       // index in Rows::ys
  int x0, x1;    // dbu, aligned to sites
  int used = 0;  // dbu
};
struct Rows {
  int h = 0, sw = 0;
  std::vector<int> ys;                  // sorted row origins
  std::vector<Orient> orient;
  std::vector<std::vector<int>> segOf;  // per y: segment indices sorted by x
  std::vector<Seg> segs;
  int nearest(int y) const {
    int k = (int)(std::lower_bound(ys.begin(), ys.end(), y) - ys.begin());
    if (k == (int)ys.size()) return k - 1;
    if (k > 0 && y - ys[k - 1] <= ys[k] - y) return k - 1;
    return k;
  }
};

Rows makeRows(const Db& db) {
  if (db.rows.empty()) fail("DPL", 1, "create the floorplan before placement");
  Rows R;
  R.h = db.rowHeight();
  R.sw = db.siteWidth();
  std::map<int, std::vector<std::pair<int, int>>> byY;
  std::map<int, Orient> o;
  for (auto& r : db.rows) {
    if (db.tech.sites[r.site].h != R.h) continue;
    byY[r.y].emplace_back(r.x, r.x + r.n * r.step);
    o[r.y] = r.o;
  }
  std::vector<Rect> fixed;
  for (size_t i = 0; i < db.insts.size(); i++) if (!db.insts[i].dead && db.insts[i].stat == PStat::FIXED) fixed.push_back(db.instBox((int)i));
  for (auto& b : db.pblocks) if (!b.soft && b.maxDensity <= 0) fixed.push_back(b.r);
  for (auto& y : byY) { R.ys.push_back(y.first); R.orient.push_back(o[y.first]); }
  std::vector<std::vector<Rect>> perRow(R.ys.size());
  for (auto& f : fixed) {
    int k = (int)(std::upper_bound(R.ys.begin(), R.ys.end(), f.ly - R.h) - R.ys.begin());
    for (; k < (int)R.ys.size() && R.ys[k] < f.hy; k++) if (R.ys[k] + R.h > f.ly) perRow[k].push_back(f);
  }
  R.segOf.resize(R.ys.size());
  int k = 0;
  for (auto& y : byY) {
    auto& v = y.second;
    std::sort(v.begin(), v.end());
    auto& f = perRow[k];
    std::sort(f.begin(), f.end(), [](const Rect& a, const Rect& b) { return a.lx < b.lx; });
    for (auto& iv : v) {
      int a = iv.first;
      auto push = [&](int lo, int hi) {
        lo = iv.first + (lo - iv.first + R.sw - 1) / R.sw * R.sw;
        hi = iv.first + (hi - iv.first) / R.sw * R.sw;
        if (hi - lo >= R.sw) { R.segOf[k].push_back((int)R.segs.size()); R.segs.push_back({k, lo, hi, 0}); }
      };
      for (auto& r : f) {
        if (r.hx <= a || r.lx >= iv.second) continue;
        if (r.lx > a) push(a, r.lx);
        a = std::max(a, r.hx);
      }
      if (a < iv.second) push(a, iv.second);
    }
    k++;
  }
  return R;
}

// ---------------------------------------------------------------- Abacus legalization

struct Cluster { double e, q, w; int first; double x; };  // weight, weighted target, width, first cell index
struct SegState {
  std::vector<int> cells;  // in order
  std::vector<Cluster> cl;
  double used = 0;
};

class Abacus {
 public:
  explicit Abacus(Db& d) : db(d), R(makeRows(d)), st(R.segs.size()) {}
  Db& db;
  Rows R;
  std::vector<SegState> st;

  // Position of a cell appended to a segment, without changing it.
  double trial(int s, double x, double w) const {
    const Seg& S = R.segs[s];
    const SegState& T = st[s];
    if (T.used + w > S.x1 - S.x0) return -1e18;
    double e = 1, q = x, cw = w;
    double cx = clampX(q / e, cw, S);
    int k = (int)T.cl.size() - 1;
    while (k >= 0 && T.cl[k].x + T.cl[k].w > cx) {
      const Cluster& p = T.cl[k];
      q = p.q + (q - e * p.w);
      e += p.e;
      cw += p.w;
      cx = clampX(q / e, cw, S);
      k--;
    }
    return cx + cw - w;
  }
  static double clampX(double x, double w, const Seg& S) { return std::max<double>(S.x0, std::min<double>(S.x1 - w, x)); }
  void insert(int s, int cell, double x, double w) {
    const Seg& S = R.segs[s];
    SegState& T = st[s];
    Cluster c{1, x, w, (int)T.cells.size(), 0};
    T.cells.push_back(cell);
    T.used += w;
    c.x = clampX(c.q / c.e, c.w, S);
    while (!T.cl.empty() && T.cl.back().x + T.cl.back().w > c.x) {
      Cluster p = T.cl.back();
      T.cl.pop_back();
      p.q += c.q - c.e * p.w;
      p.e += c.e;
      p.w += c.w;
      p.x = clampX(p.q / p.e, p.w, S);
      c = p;
    }
    T.cl.push_back(c);
  }
};

// A cell fits into no row piece although the rows have room in total. Moves smaller cells out of one piece
// into the gaps of others.
bool makeRoom(Abacus& A, int cell) {
  Db& db = A.db;
  const Rows& R = A.R;
  const int ns = (int)R.segs.size();
  auto width = [&](int c) { return (double)db.macOf(c).w; };
  auto room = [&](int s) { return R.segs[s].x1 - R.segs[s].x0 - A.st[s].used; };
  auto way = [&](int c, int s) {  // from the place of a cell to a piece
    const Seg& S = R.segs[s];
    const double x = db.insts[c].x;
    return std::fabs((double)R.ys[S.row] - db.insts[c].y) + std::max({0.0, S.x0 - x, x + width(c) - S.x1});
  };
  const double w = width(cell);
  double best = 1e18;
  int to = -1;
  std::vector<std::pair<int, int>> moves;  // cell, new piece
  for (int s = 0; s < ns; s++) {
    double cost = way(cell, s), need = w - room(s);
    if (R.segs[s].x1 - R.segs[s].x0 < w || cost >= best) continue;
    std::vector<int> v;
    for (int c : A.st[s].cells) if (width(c) < w) v.push_back(c);
    std::sort(v.begin(), v.end(), [&](int a, int b) { return width(a) != width(b) ? width(a) > width(b) : a < b; });
    std::map<int, double> taken;
    std::vector<std::pair<int, int>> mv;
    for (int c : v) {
      if (need <= 0 || cost >= best) break;
      int t = -1;
      double d = 1e18;
      for (int k = 0; k < ns; k++) {
        if (k == s || room(k) < width(c)) continue;
        auto it = taken.find(k);
        if (it != taken.end() && room(k) - it->second < width(c)) continue;
        if (double q = way(c, k); q < d) { d = q; t = k; }
      }
      if (t < 0) continue;
      mv.emplace_back(c, t);
      taken[t] += width(c);
      need -= width(c);
      cost += d;
    }
    if (need > 0 || cost >= best) continue;
    best = cost;
    to = s;
    moves = std::move(mv);
  }
  if (to < 0) return false;
  std::map<int, std::vector<int>> now;  // the changed pieces and their cells
  now[to] = A.st[to].cells;
  now[to].push_back(cell);
  for (auto& m : moves) {
    auto& from = now[to];
    from.erase(std::find(from.begin(), from.end(), m.first));
    if (!now.count(m.second)) now[m.second] = A.st[m.second].cells;
    now[m.second].push_back(m.first);
  }
  for (auto& e : now) {
    std::sort(e.second.begin(), e.second.end(), [&](int a, int b) {
      const double xa = db.insts[a].x + width(a) / 2, xb = db.insts[b].x + width(b) / 2;
      return xa != xb ? xa < xb : a < b;
    });
    A.st[e.first] = SegState();
    for (int c : e.second) A.insert(e.first, c, db.insts[c].x, width(c));
  }
  return true;
}

}  // namespace

LegalizeResult legalize(Db& db, bool verbose) {
  Timer tm;
  Abacus A(db);
  Rows& R = A.R;
  std::vector<int> cells;
  LegalizeResult res;
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat == PStat::FIXED || !db.mac(I).isCore()) continue;
    if (I.stat == PStat::NONE) fail("DPL", 2, "%s has no location; run global_placement first", I.name.c_str());
    if (db.mac(I).h != R.h) fail("DPL", 3, "%s (%s) is not one row high; multi-height cells are not supported yet", I.name.c_str(), db.mac(I).name.c_str());
    cells.push_back((int)i);
  }
  std::sort(cells.begin(), cells.end(), [&](int a, int b) {
    int64_t xa = 2LL * db.insts[a].x + db.macOf(a).w / 2, xb = 2LL * db.insts[b].x + db.macOf(b).w / 2;
    return xa != xb ? xa < xb : a < b;
  });
  std::vector<Point> org(db.insts.size());
  for (int c : cells) org[c] = Point(db.insts[c].x, db.insts[c].y);
  std::vector<int> left;  // cells without a place
  for (int c : cells) {
    const Inst& I = db.insts[c];
    double w = db.mac(I).w;
    int k0 = R.nearest(I.y);
    double best = 1e18;
    int bs = -1;
    for (int d = 0; d < (int)R.ys.size(); d++) {
      bool any = false;
      for (int sg = -1; sg <= 1; sg += 2) {
        int k = k0 + sg * d;
        if (d == 0 && sg > 0) continue;
        if (k < 0 || k >= (int)R.ys.size()) continue;
        double dy = std::fabs((double)R.ys[k] - I.y);
        if (dy >= best) continue;
        any = true;
        for (int s : R.segOf[k]) {
          const Seg& S = R.segs[s];
          double far = std::max({0.0, (double)S.x0 - I.x, I.x + w - S.x1});
          if (far + dy >= best) continue;
          double x = A.trial(s, I.x, w);
          if (x < -1e17) continue;
          double cost = std::fabs(x - I.x) + dy;
          if (cost < best) { best = cost; bs = s; }
        }
      }
      if (!any && d > 0 && best < 1e17) break;
    }
    if (bs < 0) { left.push_back(c); continue; }
    A.insert(bs, c, I.x, w);
  }
  std::stable_sort(left.begin(), left.end(), [&](int a, int b) { return db.macOf(a).w > db.macOf(b).w; });
  for (int c : left) if (!makeRoom(A, c)) res.failed++;
  if (res.failed) fail("DPL", 4, "%d cells do not fit into the rows; the floorplan needs more room", res.failed);
  // Snap clusters to sites, keeping the order.
  double sum = 0, mx = 0;
  for (size_t s = 0; s < R.segs.size(); s++) {
    const Seg& S = R.segs[s];
    SegState& T = A.st[s];
    int prev = S.x0;
    for (size_t k = 0; k < T.cl.size(); k++) {
      size_t e = k + 1 < T.cl.size() ? T.cl[k + 1].first : T.cells.size();
      int x = S.x0 + (int)std::lround((T.cl[k].x - S.x0) / R.sw) * R.sw;
      x = std::max(x, prev);
      x = std::min(x, S.x0 + (int)((S.x1 - T.cl[k].w - S.x0) / R.sw + 1e-6) * R.sw);
      if (x < prev) x = prev;
      for (size_t i = T.cl[k].first; i < e; i++) {
        Inst& I = db.insts[T.cells[i]];
        I.x = x;
        I.y = R.ys[S.row];
        bool flip = I.o == Orient::FN || I.o == Orient::S;
        I.o = flip ? flipY(R.orient[S.row]) : R.orient[S.row];
        I.stat = PStat::PLACED;
        int w = db.mac(I).w;
        x += (w + R.sw - 1) / R.sw * R.sw;
      }
      prev = x;
    }
    // Rounding may push the last cells over the end: shift back from the right.
    int lim = S.x1;
    for (size_t i = T.cells.size(); i-- > 0;) {
      Inst& I = db.insts[T.cells[i]];
      int w = (db.mac(I).w + R.sw - 1) / R.sw * R.sw;
      if (I.x + w <= lim) break;
      I.x = lim - w;
      lim = I.x;
    }
  }
  for (int c : cells) {
    double d = (double)std::abs(db.insts[c].x - org[c].x) + std::abs(db.insts[c].y - org[c].y);
    sum += d; mx = std::max(mx, d);
    if (d > 0) res.moved++;
  }
  res.cells = (int)cells.size();
  res.avgDisp = cells.empty() ? 0 : db.toUm(1) * sum / cells.size();
  res.maxDisp = db.toUm(1) * mx;
  db.placeRev++;
  if (verbose) info("DPL", 5, "legalized %d cells, displacement avg %.2f um, max %.2f um, HPWL %.1f um, %.1fs", res.cells, res.avgDisp, res.maxDisp, db.toUm(db.totalHpwl()), tm.sec());
  return res;
}

// ---------------------------------------------------------------- detailed placement

namespace {

class Detail {
 public:
  Detail(Db& d, const std::vector<float>* nw) : db(d), R(makeRows(d)), W(nw) { build(); }
  Db& db;
  Rows R;
  const std::vector<float>* W;
  std::vector<std::vector<int>> cellsOf;  // per segment, sorted by x
  std::vector<int> segOf, idx;            // per inst
  std::vector<Point> pp;                  // pin positions
  std::vector<Point> off;                 // pin offsets in the N orientation
  std::vector<std::vector<int>> netsOf;   // signal nets per inst

  bool counted(int n) const { const Net& N = db.nets[n]; return !N.dead && !isPG(N.use) && N.use != Use::TIEOFF && N.pins.size() > 1 && N.pins.size() <= 200; }
  float weight(int n) const { return W && n < (int)W->size() ? (*W)[n] : 1.f; }

  void build() {
    size_t N = db.insts.size();
    segOf.assign(N, -1);
    idx.assign(N, -1);
    netsOf.resize(N);
    pp.resize(db.pins.size());
    off.resize(db.pins.size());
    cellsOf.resize(R.segs.size());
    for (size_t p = 0; p < db.pins.size(); p++) {
      const Pin& P = db.pins[p];
      if (P.net < 0 || db.isPGNet(P.net)) continue;
      if (P.inst >= 0 && db.insts[P.inst].dead) continue;
      if (!db.pinPlaced((int)p)) continue;
      pp[p] = db.pinLoc((int)p);
      if (P.inst >= 0) {
        const Macro& m = db.macOf(P.inst);
        Rect b = Rect::empty();
        for (auto& s : m.terms[P.term].shapes) if (db.tech.layers[s.layer].isRouting()) b.merge(s.r);
        if (b.isEmpty()) b = Rect(0, 0, m.w, m.h);
        off[p] = b.center();
      }
    }
    for (size_t i = 0; i < N; i++) {
      const Inst& I = db.insts[i];
      if (I.dead) continue;
      for (int p : I.pins) { int n = db.pins[p].net; if (n >= 0 && counted(n)) netsOf[i].push_back(n); }
      std::sort(netsOf[i].begin(), netsOf[i].end());
      netsOf[i].erase(std::unique(netsOf[i].begin(), netsOf[i].end()), netsOf[i].end());
      if (I.stat == PStat::FIXED || !db.mac(I).isCore()) continue;
      int k = R.nearest(I.y);
      for (int s : R.segOf[k]) if (I.x >= R.segs[s].x0 && I.x < R.segs[s].x1) { segOf[i] = s; cellsOf[s].push_back((int)i); break; }
      if (segOf[i] < 0) fail("DPL", 10, "%s is not in a row; run detailed_placement first", I.name.c_str());
    }
    for (size_t s = 0; s < cellsOf.size(); s++) reindex((int)s, true);
  }
  void reindex(int s, bool sort = false) {
    auto& v = cellsOf[s];
    if (sort) std::sort(v.begin(), v.end(), [&](int a, int b) { return db.insts[a].x < db.insts[b].x; });
    for (size_t i = 0; i < v.size(); i++) idx[v[i]] = (int)i;
  }
  int width(int i) const { return db.macOf(i).w; }
  void updatePins(int i) {
    const Inst& I = db.insts[i];
    const Macro& m = db.mac(I);
    for (int p : I.pins) {
      if (db.pins[p].net < 0) continue;
      Point q = orientPoint(off[p], I.o, m.w, m.h);
      pp[p] = Point(I.x + q.x, I.y + q.y);
    }
  }
  void moveTo(int i, int x, int row) {
    Inst& I = db.insts[i];
    bool flip = I.o == Orient::FN || I.o == Orient::S;
    I.x = x;
    I.y = R.ys[row];
    I.o = flip ? flipY(R.orient[row]) : R.orient[row];
    updatePins(i);
  }
  double netLen(int n) const {
    int lx = INT32_MAX, hx = INT32_MIN, ly = INT32_MAX, hy = INT32_MIN;
    for (int p : db.nets[n].pins) { const Point& q = pp[p]; lx = std::min(lx, q.x); hx = std::max(hx, q.x); ly = std::min(ly, q.y); hy = std::max(hy, q.y); }
    return (double)(hx - lx) + (hy - ly);
  }
  double cost(int a, int b = -1, int c = -1) const {
    double s = 0;
    for (int n : netsOf[a]) s += netLen(n) * weight(n);
    if (b >= 0) for (int n : netsOf[b]) if (!std::binary_search(netsOf[a].begin(), netsOf[a].end(), n)) s += netLen(n) * weight(n);
    if (c >= 0) for (int n : netsOf[c]) if (!std::binary_search(netsOf[a].begin(), netsOf[a].end(), n) && !std::binary_search(netsOf[b].begin(), netsOf[b].end(), n)) s += netLen(n) * weight(n);
    return s;
  }
  int leftEnd(int s, int k) const { return k > 0 ? db.insts[cellsOf[s][k - 1]].x + width(cellsOf[s][k - 1]) : R.segs[s].x0; }
  int rightEnd(int s, int k) const { return k + 1 < (int)cellsOf[s].size() ? db.insts[cellsOf[s][k + 1]].x : R.segs[s].x1; }
  int snapX(int s, int x) const { return R.segs[s].x0 + (int)std::floor((double)(x - R.segs[s].x0) / R.sw) * R.sw; }

  // Cell area per bin and its limit. Without limits only the wire length counts.
  int nbx = 0, nby = 0, bs = 0;
  std::vector<double> use, lim;
  int binOf(int i) const {
    const Inst& I = db.insts[i];
    int x = (I.x + width(i) / 2 - db.die.lx) / bs, y = (I.y + R.h / 2 - db.die.ly) / bs;
    return std::max(0, std::min(nby - 1, y)) * nbx + std::max(0, std::min(nbx - 1, x));
  }
  void countUse() {
    std::fill(use.begin(), use.end(), 0);
    for (size_t i = 0; i < db.insts.size(); i++) if (segOf[i] >= 0) use[binOf((int)i)] += width((int)i);
  }
  // A bin may take as many cells as now, and more where the tracks have room: twice the cells need
  // about twice the tracks.
  void setLimits(int gx, int gy, const std::vector<float>& ratio) {
    bs = 6 * R.h;
    nbx = db.die.w() / bs + 1;
    nby = db.die.h() / bs + 1;
    use.assign((size_t)nbx * nby, 0);
    lim.assign(use.size(), 0);
    countUse();
    for (int y = 0; y < nby; y++) for (int x = 0; x < nbx; x++) {
      Rect b(db.die.lx + x * bs, db.die.ly + y * bs, std::min(db.die.hx, db.die.lx + (x + 1) * bs), std::min(db.die.hy, db.die.ly + (y + 1) * bs));
      if (b.w() <= 0 || b.h() <= 0) continue;
      double r = 0;
      int k = 0;
      int x0 = (int)((double)(b.lx - db.die.lx) / db.die.w() * gx), x1 = (int)((double)(b.hx - 1 - db.die.lx) / db.die.w() * gx);
      int y0 = (int)((double)(b.ly - db.die.ly) / db.die.h() * gy), y1 = (int)((double)(b.hy - 1 - db.die.ly) / db.die.h() * gy);
      for (int v = y0; v <= y1; v++) for (int u = x0; u <= x1; u++) { r += ratio[(size_t)v * gx + u]; k++; }
      r /= std::max(1, k);
      double rowLen = (double)b.w() * b.h() / R.h;  // length of row in the bin
      size_t q = (size_t)y * nbx + x;
      lim[q] = r < 1 ? std::max(use[q] / std::max(0.2, r), 0.5 * (1 - r) * rowLen) : use[q];
    }
  }
  bool room(int i, int from, int leaves = 0) const {
    if (lim.empty()) return true;
    int to = binOf(i);
    return to == from || width(i) <= leaves || use[to] + width(i) - leaves <= lim[to];
  }

  // Median box of the nets of a cell without the cell itself.
  bool optimalRegion(int i, Rect& r) const {
    static thread_local std::vector<int> xs, ys;
    xs.clear();
    ys.clear();
    for (int n : netsOf[i]) {
      int lx = INT32_MAX, hx = INT32_MIN, ly = INT32_MAX, hy = INT32_MIN;
      for (int p : db.nets[n].pins) {
        if (db.pins[p].inst == i) continue;
        const Point& q = pp[p];
        lx = std::min(lx, q.x); hx = std::max(hx, q.x); ly = std::min(ly, q.y); hy = std::max(hy, q.y);
      }
      if (lx > hx) continue;
      int rep = std::max(1, (int)std::lround(weight(n)));
      for (int k = 0; k < rep; k++) { xs.push_back(lx); xs.push_back(hx); ys.push_back(ly); ys.push_back(hy); }
    }
    if (xs.empty()) return false;
    size_t m = xs.size() / 2;
    std::nth_element(xs.begin(), xs.begin() + m, xs.end());
    r.hx = xs[m];
    r.lx = *std::max_element(xs.begin(), xs.begin() + m);
    std::nth_element(ys.begin(), ys.begin() + m, ys.end());
    r.hy = ys[m];
    r.ly = *std::max_element(ys.begin(), ys.begin() + m);
    return true;
  }

  int swaps = 0, moves = 0, reorders = 0;

  void globalSwap(bool vertical) {
    std::vector<int> ord;
    for (size_t i = 0; i < db.insts.size(); i++) if (segOf[i] >= 0) ord.push_back((int)i);
    std::mt19937 g(11);
    std::shuffle(ord.begin(), ord.end(), g);
    for (int i : ord) {
      Rect opt;
      if (!optimalRegion(i, opt)) continue;
      const Inst I = db.insts[i];
      int wi = width(i);
      Point c(I.x + wi / 2, I.y + R.h / 2);
      int tx, ty;
      if (vertical) {
        // One row up or down, near the current x.
        if (c.y >= opt.ly && c.y <= opt.hy) continue;
        tx = std::max(opt.lx, std::min(opt.hx, c.x));
        if (std::abs(tx - c.x) > 10 * R.h) tx = c.x;
        ty = c.y + (c.y < opt.ly ? R.h : -R.h);
      } else {
        if (opt.bloat(R.h / 2).contains(c)) continue;
        tx = std::max(opt.lx, std::min(opt.hx, c.x));
        ty = std::max(opt.ly, std::min(opt.hy, c.y));
      }
      int k0 = R.nearest(ty - R.h / 2);
      double base = cost(i), best = -1e-3 * R.h;
      int bestJ = -1, bestS = -1, bestX = 0, bestXj = 0;
      const int bi = lim.empty() ? 0 : binOf(i);
      int si = segOf[i], ki = idx[i];
      int li = leftEnd(si, ki), ri = rightEnd(si, ki);
      for (int dk = -1; dk <= 1; dk++) {
        int k = k0 + dk;
        if (k < 0 || k >= (int)R.ys.size() || (vertical && dk)) continue;
        for (int s : R.segOf[k]) {
          const Seg& S = R.segs[s];
          if (S.x1 < tx - 8 * R.h || S.x0 > tx + 8 * R.h) continue;
          auto& v = cellsOf[s];
          int pos = (int)(std::lower_bound(v.begin(), v.end(), tx, [&](int a, int x) { return db.insts[a].x < x; }) - v.begin());
          for (int q = std::max(-1, pos - 4); q < std::min((int)v.size(), pos + 4); q++) {
            // Gap after cell q (or before the first cell).
            int a = q >= 0 ? db.insts[v[q]].x + width(v[q]) : S.x0, b = q + 1 < (int)v.size() ? db.insts[v[q + 1]].x : S.x1;
            if (!(s == si && (q == ki || q + 1 == ki)) && b - a >= wi) {
              int x = std::max(a, std::min(b - wi, tx - wi / 2));
              x = std::max(a, snapX(s, x));
              moveTo(i, x, k);
              double d = cost(i) - base;
              if (d < best && room(i, bi)) { best = d; bestJ = -1; bestS = s; bestX = x; }
              restore(i, I);
            }
            if (q < 0) continue;
            int j = v[q];
            if (j == i) continue;
            const Inst J = db.insts[j];
            int wj = width(j);
            // Room for each cell at the other place.
            int lj = leftEnd(s, q), rj = rightEnd(s, q);
            if (s == si && std::abs(q - ki) == 1) continue;
            if (rj - lj < wi || ri - li < wj) continue;
            int xi = std::max(lj, std::min(rj - wi, J.x + (wj - wi) / 2)), xj = std::max(li, std::min(ri - wj, I.x + (wi - wj) / 2));
            xi = std::max(lj, snapX(s, xi));
            xj = std::max(li, snapX(si, xj));
            double b0 = cost(i, j);
            int bj = lim.empty() ? 0 : binOf(j);
            moveTo(i, xi, k);
            moveTo(j, xj, R.segs[si].row);
            double d = cost(i, j) - b0;
            if (d < best && !(room(i, bi, wj) && room(j, bj, wi))) d = 0;
            restore(i, I);
            restore(j, J);
            if (d < best) { best = d; bestJ = j; bestS = s; bestX = xi; bestXj = xj; }
          }
        }
      }
      if (bestS < 0) continue;
      if (!lim.empty()) { use[bi] -= wi; if (bestJ >= 0) use[binOf(bestJ)] -= width(bestJ); }
      if (bestJ < 0) {
        cellsOf[si].erase(cellsOf[si].begin() + ki);
        reindex(si);
        moveTo(i, bestX, R.segs[bestS].row);
        auto& v = cellsOf[bestS];
        v.insert(std::upper_bound(v.begin(), v.end(), bestX, [&](int x, int a) { return x < db.insts[a].x; }), i);
        segOf[i] = bestS;
        reindex(bestS);
        moves++;
      } else {
        int kj = idx[bestJ];
        moveTo(i, bestX, R.segs[bestS].row);
        moveTo(bestJ, bestXj, R.segs[si].row);
        cellsOf[si][ki] = bestJ;
        cellsOf[bestS][kj] = i;
        segOf[i] = bestS; segOf[bestJ] = si;
        idx[i] = kj; idx[bestJ] = ki;
        swaps++;
      }
      if (!lim.empty()) { use[binOf(i)] += wi; if (bestJ >= 0) use[binOf(bestJ)] += width(bestJ); }
    }
  }
  void restore(int i, const Inst& I) {
    Inst& J = db.insts[i];
    J.x = I.x; J.y = I.y; J.o = I.o;
    updatePins(i);
  }

  void reorder() {
    for (size_t s = 0; s < cellsOf.size(); s++) {
      auto& v = cellsOf[s];
      for (int k = 0; k + 2 < (int)v.size(); k++) {
        int c[3] = {v[k], v[k + 1], v[k + 2]};
        int lo = leftEnd((int)s, k), hi = rightEnd((int)s, k + 2);
        int tot = width(c[0]) + width(c[1]) + width(c[2]);
        if (hi - lo > tot + 40 * R.sw) continue;
        Inst sv[3] = {db.insts[c[0]], db.insts[c[1]], db.insts[c[2]]};
        double base = cost(c[0], c[1], c[2]), best = -1e-3 * R.h;
        int perm[3] = {0, 1, 2}, bp[3] = {0, 1, 2}, bx[3] = {0, 0, 0};
        bool found = false;
        int row = R.segs[s].row;
        do {
          // Try the block at its left, original and right position.
          int slack = (hi - lo - tot) / R.sw * R.sw;
          int st = std::min(std::max(0, (sv[0].x - lo) / R.sw * R.sw), slack);
          int starts[3] = {0, st, slack};
          for (int t = 0; t < 3; t++) {
            if (t && starts[t] == starts[t - 1]) continue;
            int x = lo + starts[t], xs[3];
            for (int q = 0; q < 3; q++) { xs[q] = x; moveTo(c[perm[q]], x, row); x += width(c[perm[q]]); }
            double d = cost(c[0], c[1], c[2]) - base;
            if (d < best) { best = d; found = true; for (int q = 0; q < 3; q++) { bp[q] = perm[q]; bx[q] = xs[q]; } }
          }
        } while (std::next_permutation(perm, perm + 3));
        for (int q = 0; q < 3; q++) restore(c[q], sv[q]);
        if (found) {
          for (int q = 0; q < 3; q++) { moveTo(c[bp[q]], bx[q], row); v[k + q] = c[bp[q]]; idx[c[bp[q]]] = k + q; }
          reorders++;
        }
      }
    }
  }

  // Optimal positions for a fixed order: clusters sit at the median of their break points.
  void shift() {
    struct Cl { std::vector<int> bp; int w; int first; int x; };
    for (size_t s = 0; s < cellsOf.size(); s++) {
      auto& v = cellsOf[s];
      if (v.empty()) continue;
      const Seg& S = R.segs[s];
      std::vector<Cl> cl;
      auto place = [&](Cl& c) {
        int x;
        if (c.bp.empty()) x = db.insts[v[c.first]].x;
        else {
          size_t m = c.bp.size() / 2;
          std::nth_element(c.bp.begin(), c.bp.begin() + m, c.bp.end());
          int hi = c.bp[m], lo = *std::max_element(c.bp.begin(), c.bp.begin() + m);
          int cur = db.insts[v[c.first]].x;
          x = std::max(lo, std::min(hi, cur));
        }
        c.x = std::max(S.x0, std::min(S.x1 - c.w, snapX((int)s, x)));
      };
      for (size_t k = 0; k < v.size(); k++) {
        int i = v[k];
        Cl c;
        c.w = width(i);
        c.first = (int)k;
        const Inst& I = db.insts[i];
        for (int n : netsOf[i]) {
          int lx = INT32_MAX, hx = INT32_MIN, mine = 0, cnt = 0;
          for (int p : db.nets[n].pins) {
            if (db.pins[p].inst == i) { mine += pp[p].x - I.x; cnt++; continue; }
            lx = std::min(lx, pp[p].x); hx = std::max(hx, pp[p].x);
          }
          if (lx > hx || !cnt) continue;
          int o = mine / cnt, rep = std::max(1, (int)std::lround(weight(n)));
          for (int q = 0; q < rep; q++) { c.bp.push_back(lx - o); c.bp.push_back(hx - o); }
        }
        place(c);
        while (!cl.empty() && cl.back().x + cl.back().w > c.x) {
          Cl p = std::move(cl.back());
          cl.pop_back();
          for (int b : c.bp) p.bp.push_back(b - p.w);
          p.w += c.w;
          c = std::move(p);
          place(c);
        }
        cl.push_back(std::move(c));
      }
      // Keep the result only when the segment gets better.
      std::vector<int> old;
      double before = 0, after = 0;
      std::vector<int> nets;
      for (int i : v) { old.push_back(db.insts[i].x); nets.insert(nets.end(), netsOf[i].begin(), netsOf[i].end()); }
      std::sort(nets.begin(), nets.end());
      nets.erase(std::unique(nets.begin(), nets.end()), nets.end());
      for (int n : nets) before += netLen(n) * weight(n);
      if (!lim.empty()) for (int i : v) use[binOf(i)] -= width(i);
      for (size_t c = 0; c < cl.size(); c++) {
        int x = cl[c].x;
        size_t e = c + 1 < cl.size() ? cl[c + 1].first : v.size();
        for (size_t k = cl[c].first; k < e; k++) { moveTo(v[k], x, S.row); x += width(v[k]); }
      }
      for (int n : nets) after += netLen(n) * weight(n);
      bool full = false;
      if (!lim.empty()) for (int i : v) { int b = binOf(i); use[b] += width(i); full |= use[b] > lim[b]; }
      if (after > before || full) {
        if (!lim.empty()) for (int i : v) use[binOf(i)] -= width(i);
        for (size_t k = 0; k < v.size(); k++) moveTo(v[k], old[k], S.row);
        if (!lim.empty()) for (int i : v) use[binOf(i)] += width(i);
      }
    }
  }

  int mirror() {
    int n = 0;
    for (size_t i = 0; i < db.insts.size(); i++) {
      if (segOf[i] < 0 || netsOf[i].empty()) continue;
      double a = cost((int)i);
      db.insts[i].o = flipY(db.insts[i].o);
      updatePins((int)i);
      if (cost((int)i) < a - 1e-6) { n++; continue; }
      db.insts[i].o = flipY(db.insts[i].o);
      updatePins((int)i);
    }
    return n;
  }
};

}  // namespace

void improvePlacement(Db& db, const DetailOptions& o) {
  Timer tm;
  int64_t before = db.totalHpwl();
  Detail D(db, o.netWeight);
  int gx, gy;
  std::vector<float> ratio;
  if (o.congestion && o.congestion(gx, gy, ratio)) D.setLimits(gx, gy, ratio);
  int flips = D.mirror();
  for (int p = 0; p < o.passes; p++) {
    int64_t h0 = db.totalHpwl();
    D.globalSwap(false);
    D.globalSwap(true);
    D.reorder();
    if (!D.lim.empty()) D.countUse();
    D.shift();
    flips += D.mirror();
    int64_t h1 = db.totalHpwl();
    if (h0 - h1 < h0 / 500) break;
  }
  db.placeRev++;
  int64_t after = db.totalHpwl();
  if (o.verbose)
    info("DPL", 11, "detailed placement: HPWL %.1f -> %.1f um (%.1f%%), %d swaps, %d moves, %d reorders, %d flips, %.1fs", db.toUm(before), db.toUm(after), before ? 100.0 * (after - before) / before : 0, D.swaps,
         D.moves, D.reorders, flips, tm.sec());
  metric("dpl_hpwl_um", db.toUm(after));
}

int64_t mirrorCells(Db& db, const std::vector<float>* w) {
  int64_t b = db.totalHpwl();
  Detail D(db, w);
  int n = D.mirror();
  db.placeRev++;
  int64_t a = db.totalHpwl();
  info("DPL", 12, "mirrored %d cells, HPWL %.1f -> %.1f um", n, db.toUm(b), db.toUm(a));
  return b - a;
}

int checkPlacement(Db& db, bool verbose) {
  std::map<int, std::vector<const Row*>> rows;
  for (auto& r : db.rows) rows[r.y].push_back(&r);
  int unplaced = 0, offRow = 0, offSite = 0, orient = 0, overlap = 0;
  std::map<int, std::vector<std::pair<int, int>>> byY;  // row -> (x, inst)
  int shown = 0;
  auto show = [&](const char* k, int i, int j = -1) { if (verbose && shown++ < 10) out("  %s: %s%s%s", k, db.insts[i].name.c_str(), j >= 0 ? " and " : "", j >= 0 ? db.insts[j].name.c_str() : ""); };
  std::vector<Rect> blocks;
  std::vector<int> bi;
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead) continue;
    if (I.stat == PStat::NONE) { unplaced++; show("not placed", (int)i); continue; }
    if (!db.mac(I).isCore()) { blocks.push_back(db.instBox((int)i)); bi.push_back((int)i); continue; }
    auto it = rows.find(I.y);
    const Row* r = nullptr;
    if (it != rows.end()) for (auto q : it->second) if (I.x >= q->x && I.x + db.mac(I).w <= q->x + q->n * q->step) r = q;
    if (!r) { offRow++; show("outside the rows", (int)i); continue; }
    if ((I.x - r->x) % r->step) { offSite++; show("off the site grid", (int)i); }
    if (I.o != r->o && I.o != flipY(r->o)) { orient++; show("wrong orientation", (int)i); }
    byY[I.y].emplace_back(I.x, (int)i);
  }
  for (auto& e : byY) {
    std::sort(e.second.begin(), e.second.end());
    int end = INT32_MIN, last = -1;
    for (auto& c : e.second) {
      if (c.first < end) { overlap++; show("overlap", last, c.second); }
      int hx = c.first + db.macOf(c.second).w;
      if (hx > end) { end = hx; last = c.second; }
    }
    for (size_t b = 0; b < blocks.size(); b++) {
      if (blocks[b].hy <= e.first || blocks[b].ly >= e.first + db.rowHeight()) continue;
      for (auto& c : e.second) if (db.instBox(c.second).overlaps(blocks[b])) { overlap++; show("overlap", c.second, bi[b]); }
    }
  }
  int bad = unplaced + offRow + offSite + orient + overlap;
  if (verbose) {
    if (bad) warn("DPL", 20, "placement check: %d unplaced, %d outside rows, %d off site, %d wrong orientation, %d overlaps", unplaced, offRow, offSite, orient, overlap);
    else info("DPL", 21, "placement check: %d cells, no problems", db.liveInsts());
  }
  return bad;
}

int removeFillers(Db& db) {
  int n = 0;
  for (size_t i = 0; i < db.insts.size(); i++) if (!db.insts[i].dead && db.mac(db.insts[i]).isFiller() && db.insts[i].src == Src::DIST) { db.deleteInst((int)i); n++; }
  return n;
}

int placeFillers(Db& db, const std::vector<int>& masters, const std::string& prefix) {
  removeFillers(db);
  Rows R = makeRows(db);
  std::vector<int> ms = masters;
  std::sort(ms.begin(), ms.end(), [&](int a, int b) { return db.macros[a].w > db.macros[b].w; });
  if (ms.empty()) fail("DPL", 30, "no filler cells were given");
  std::vector<std::vector<std::pair<int, int>>> occ(R.segs.size());
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat != PStat::PLACED || !db.mac(I).isCore()) continue;
    int k = R.nearest(I.y);
    for (int s : R.segOf[k]) if (I.x >= R.segs[s].x0 && I.x < R.segs[s].x1) { occ[s].emplace_back(I.x, I.x + db.mac(I).w); break; }
  }
  // Power pins of the fillers join the nets of their neighbours.
  std::map<std::string, int> pg;
  for (auto& i : db.insts) {
    if (i.dead) continue;
    const Macro& m = db.mac(i);
    for (size_t t = 0; t < m.terms.size(); t++) if (isPG(m.terms[t].use) && db.pins[i.pins[t]].net >= 0 && !pg.count(m.terms[t].name)) pg[m.terms[t].name] = db.pins[i.pins[t]].net;
    if (pg.size() >= 4) break;
  }
  int cnt = 0, holes = 0;
  for (size_t s = 0; s < R.segs.size(); s++) {
    auto& v = occ[s];
    std::sort(v.begin(), v.end());
    v.emplace_back(R.segs[s].x1, R.segs[s].x1);
    int x = R.segs[s].x0;
    for (auto& o : v) {
      int gap = o.first - x;
      while (gap > 0) {
        int m = -1;
        for (int q : ms) if (db.macros[q].w <= gap) { m = q; break; }
        if (m < 0) { holes++; break; }
        int id = db.addInst(strf("%s%d", prefix.c_str(), ++cnt), m);
        Inst& I = db.insts[id];
        I.x = x;
        I.y = R.ys[R.segs[s].row];
        I.o = R.orient[R.segs[s].row];
        I.stat = PStat::PLACED;
        I.src = Src::DIST;
        const Macro& M = db.macros[m];
        for (size_t t = 0; t < M.terms.size(); t++) { auto it = pg.find(M.terms[t].name); if (it != pg.end()) db.pins[I.pins[t]].net = it->second; }
        x += M.w;
        gap -= M.w;
      }
      x = o.second;
    }
  }
  db.placeRev++;
  info("DPL", 31, "placed %d filler cells", cnt);
  if (holes) warn("DPL", 32, "%d gaps are smaller than the smallest filler", holes);
  return cnt;
}

}  // namespace hue

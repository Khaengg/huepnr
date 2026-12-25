#include "drt/antenna.h"

#include <algorithm>
#include <map>
#include <numeric>
#include <set>

#include "dpl/dpl.h"
#include "fp/fp.h"
#include "util/log.h"
#include "util/parallel.h"

namespace hue {
namespace {

// Area and outline length of a union of rectangles.
void unionSize(const std::vector<Rect>& v, double& area, double& perimeter) {
  area = perimeter = 0;
  if (v.size() == 1) { area = (double)v[0].w() * v[0].h(); perimeter = 2.0 * (v[0].w() + v[0].h()); return; }
  std::vector<int> xs;
  for (auto& r : v) { xs.push_back(r.lx); xs.push_back(r.hx); }
  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
  std::vector<int> byX(v.size());
  std::iota(byX.begin(), byX.end(), 0);
  std::sort(byX.begin(), byX.end(), [&](int a, int b) { return v[a].lx < v[b].lx; });
  using Seg = std::pair<int, int>;
  std::vector<Seg> prev, cur;
  std::vector<int> active;
  size_t next = 0;
  // Length covered by exactly one of two sorted lists of disjoint intervals.
  auto differ = [](const std::vector<Seg>& a, const std::vector<Seg>& b) {
    std::vector<int> e;
    for (auto& s : a) { e.push_back(s.first); e.push_back(s.second); }
    for (auto& s : b) { e.push_back(s.first); e.push_back(s.second); }
    std::sort(e.begin(), e.end());
    int64_t len = 0;
    for (size_t i = 0; i + 1 < e.size(); i += 2) len += e[i + 1] - e[i];
    return len;
  };
  for (size_t i = 0; i < xs.size(); i++) {
    cur.clear();
    if (i + 1 < xs.size()) {
      while (next < byX.size() && v[byX[next]].lx <= xs[i]) active.push_back(byX[next++]);
      active.erase(std::remove_if(active.begin(), active.end(), [&](int k) { return v[k].hx <= xs[i]; }), active.end());
      for (int k : active) cur.emplace_back(v[k].ly, v[k].hy);
      std::sort(cur.begin(), cur.end());
      size_t m = 0;
      for (auto& s : cur) {
        if (m && s.first <= cur[m - 1].second) cur[m - 1].second = std::max(cur[m - 1].second, s.second);
        else cur[m++] = s;
      }
      cur.resize(m);
      const double dx = xs[i + 1] - xs[i];
      for (auto& s : cur) area += dx * (s.second - s.first);
      perimeter += 2 * dx * cur.size();
    }
    perimeter += (double)differ(prev, cur);
    prev = cur;
  }
}

double limitFor(const Layer& L, double diff) {
  if (!L.antDiffPwl.empty()) {
    auto& p = L.antDiffPwl;
    if (diff <= p.front().first) return p.front().second;
    for (size_t i = 1; i < p.size(); i++)
      if (diff <= p[i].first) { double w = p[i].first - p[i - 1].first; return w <= 0 ? p[i].second : p[i - 1].second + (p[i].second - p[i - 1].second) * (diff - p[i - 1].first) / w; }
    return p.back().second;
  }
  // A plain ratio holds for metal without a path to a diffusion.
  return L.antRatio > 0 && diff <= 0 ? L.antRatio : 0;
}

struct Piece {
  int level;   // routing level
  Rect r;
  int pin;     // index of the pin or -1
};

void checkNet(const Db& db, int net, double margin, std::vector<AntennaViolation>& out) {
  const Net& N = db.nets[net];
  const Tech& T = db.tech;
  if (N.wires.empty() && N.vias.empty()) return;
  std::vector<Piece> s;
  struct Cut { int layer, bot, top; double area; };
  std::vector<Cut> cuts;
  for (auto& w : N.wires) s.push_back({T.layers[w.layer].level, w.rect(), -1});
  for (auto& p : N.patches) s.push_back({T.layers[p.layer].level, p.r, -1});
  for (auto& v : N.vias) {
    const ViaDef& d = T.vias[v.via];
    double a = 0;
    for (auto& c : d.cutR) a += (double)c.w() * c.h();
    cuts.push_back({d.cut, (int)s.size(), (int)s.size() + 1, a});
    s.push_back({T.layers[d.bot].level, d.botBox.shift(v.p.x, v.p.y), -1});
    s.push_back({T.layers[d.top].level, d.topBox.shift(v.p.x, v.p.y), -1});
  }
  const size_t np = N.pins.size();
  std::vector<double> gate(np, 0), diff(np, 0);
  std::vector<int> pinLevel(np, 1000);
  bool any = false;
  std::vector<LShape> ps;
  std::vector<int> firstOf(np, -1);
  for (size_t i = 0; i < np; i++) {
    const Pin& P = db.pins[N.pins[i]];
    if (P.inst >= 0) {
      const MTerm& t = db.mac(db.insts[P.inst]).terms[P.term];
      gate[i] = t.antGate;
      diff[i] = t.antDiff;
      any |= t.antGate > 0;
    }
    ps.clear();
    db.pinShapes(N.pins[i], ps);
    for (auto& q : ps) {
      if (!T.layers[q.layer].isRouting()) continue;
      pinLevel[i] = std::min(pinLevel[i], T.layers[q.layer].level);
      s.push_back({T.layers[q.layer].level, q.r, (int)i});
    }
  }
  if (!any) return;
  std::vector<int> up(s.size() + np);  // one extra element per pin joins its shapes
  std::iota(up.begin(), up.end(), 0);
  auto find = [&](int a) { while (up[a] != a) a = up[a] = up[up[a]]; return a; };
  std::vector<std::vector<int>> at(T.routing.size() + 1);
  for (size_t i = 0; i < s.size(); i++) at[s[i].level].push_back((int)i);
  std::map<int, std::vector<Rect>> area;
  for (size_t l = 0; l < at.size(); l++) {
    auto& v = at[l];
    if (v.empty()) continue;
    for (int i : v) if (s[i].pin >= 0) up[find(i)] = find((int)s.size() + s[i].pin);
    std::sort(v.begin(), v.end(), [&](int a, int b) { return s[a].r.lx < s[b].r.lx; });
    for (size_t i = 0; i < v.size(); i++)
      for (size_t j = i + 1; j < v.size() && s[v[j]].r.lx <= s[v[i]].r.hx; j++)
        if (s[v[i]].r.touches(s[v[j]].r)) up[find(v[i])] = find(v[j]);
    for (auto& c : cuts) if (s[c.top].level == (int)l) up[find(c.bot)] = find(c.top);
    // Gates and diodes of every piece that exists by now.
    std::map<int, std::pair<double, double>> sum;
    for (size_t i = 0; i < np; i++) if (pinLevel[i] <= (int)l) { auto& q = sum[find((int)s.size() + (int)i)]; q.first += gate[i]; q.second += diff[i]; }
    auto test = [&](int layer, int root, double a) {
      auto it = sum.find(root);
      if (it == sum.end() || it->second.first <= 0) return;
      double lim = limitFor(T.layers[layer], it->second.second), ratio = a / it->second.first;
      if (lim <= 0 || ratio <= lim * (1 - margin)) return;
      AntennaViolation x;
      x.net = net;
      x.layer = layer;
      x.ratio = ratio;
      x.limit = lim;
      x.gate = it->second.first;
      x.diff = it->second.second;
      for (size_t i = 0; i < np; i++) if (pinLevel[i] <= (int)l && gate[i] > 0 && find((int)s.size() + (int)i) == root) x.pins.push_back(N.pins[i]);
      out.push_back(std::move(x));
    };
    const int layer = T.routing[l];
    const Layer& L = T.layers[layer];
    if (L.antRatio > 0 || !L.antDiffPwl.empty()) {
      area.clear();
      for (int i : v) if (s[i].pin < 0) area[find(i)].push_back(s[i].r);
      for (auto& kv : area) {
        double a, p;
        unionSize(kv.second, a, p);
        test(layer, kv.first, L.antSide ? db.toUm((int64_t)p) * L.thickness : db.toUm2(a));
      }
    }
    // The cuts above this layer are etched next.
    std::map<std::pair<int, int>, double> cut;
    for (auto& c : cuts) if (s[c.bot].level == (int)l) cut[{c.layer, find(c.bot)}] += c.area;
    for (auto& kv : cut) if (T.layers[kv.first.first].antRatio > 0 || !T.layers[kv.first.first].antDiffPwl.empty()) test(kv.first.first, kv.first.second, db.toUm2(kv.second));
  }
}

}  // namespace

std::vector<AntennaViolation> checkAntennas(const Db& db, const std::vector<int>* nets, double margin) {
  std::vector<int> all;
  if (!nets) { for (size_t n = 0; n < db.nets.size(); n++) if (!db.nets[n].dead && !isPG(db.nets[n].use)) all.push_back((int)n); nets = &all; }
  std::vector<std::vector<AntennaViolation>> part(nets->size());
  parallelDynamic((int)nets->size(), [&](int i, int) { checkNet(db, (*nets)[i], margin, part[i]); }, 32);
  std::vector<AntennaViolation> v;
  for (auto& p : part) for (auto& x : p) v.push_back(std::move(x));
  return v;
}

void writeAntennaReport(const Db& db, const std::vector<AntennaViolation>& v, const std::string& file) {
  FILE* f = fopen(file.c_str(), "w");
  if (!f) fail("ANT", 1, "cannot write %s", file.c_str());
  for (auto& x : v) {
    fprintf(f, "net %s layer %s ratio %.2f limit %.2f gate %.4f diffusion %.4f pins", db.nets[x.net].name.c_str(), db.tech.layers[x.layer].name.c_str(), x.ratio, x.limit, x.gate, x.diff);
    for (int p : x.pins) fprintf(f, " %s", db.pinName(p).c_str());
    fprintf(f, "\n");
  }
  fclose(f);
}

// ---------------------------------------------------------------- repair

namespace {

// Free sites of the rows: gaps between the cells that stay. Fillers count as free.
class Gaps {
 public:
  explicit Gaps(const Db& db) : db_(db) {
    for (auto& r : db.rows) {
      auto& v = row_[r.y];
      v.push_back({r.x, r.x + r.n * r.step, r.o, r.step});
    }
    for (size_t i = 0; i < db.insts.size(); i++) {
      const Inst& I = db.insts[i];
      if (I.dead || I.stat == PStat::NONE || db.mac(I).isFiller()) continue;
      take(db.instBox((int)i));
    }
  }
  void take(const Rect& b) {
    for (auto it = row_.lower_bound(b.ly - db_.rowHeight() + 1); it != row_.end() && it->first < b.hy; ++it) {
      std::vector<Free> v;
      for (auto& f : it->second) {
        if (b.hx <= f.x0 || b.lx >= f.x1) { v.push_back(f); continue; }
        if (b.lx > f.x0) { Free g = f; g.x1 = b.lx; v.push_back(g); }
        if (b.hx < f.x1) { Free g = f; g.x0 = b.hx; v.push_back(g); }
      }
      it->second.swap(v);
    }
  }
  // Closest place for a cell of width w; the centre should be near p.
  bool closest(Point p, int w, int limit, Point& at, Orient& o) const {
    int best = limit;
    bool ok = false;
    const int h = db_.rowHeight();
    auto look = [&](const std::pair<const int, std::vector<Free>>& r) {
      int dy = std::abs(r.first + h / 2 - p.y);
      if (dy >= best) return;
      for (auto& f : r.second) {
        if (f.x1 - f.x0 < w) continue;
        int x = std::min(std::max(p.x - w / 2, f.x0), f.x1 - w);
        x = f.x0 + (x - f.x0) / f.site * f.site;
        int d = std::abs(x + w / 2 - p.x) + dy;
        if (d < best) { best = d; at = Point(x, r.first); o = f.o; ok = true; }
      }
    };
    for (auto it = row_.lower_bound(p.y - limit - h); it != row_.end() && it->first <= p.y + limit; ++it) look(*it);
    return ok;
  }

 private:
  struct Free { int x0, x1; Orient o; int site; };
  const Db& db_;
  std::map<int, std::vector<Free>> row_;
};

}  // namespace

int repairAntennas(Db& db, const AntennaOptions& o) {
  Timer tm;
  auto v = checkAntennas(db, nullptr, o.margin);
  const std::string margin = o.margin > 0 ? strf(" with %g%% margin", 100 * o.margin) : "";
  if (v.empty()) {
    info("ANT", 3, "no antenna violations%s", margin.c_str());
    metric("antenna_violations", 0);
    return 0;
  }
  const int first = (int)v.size();
  const Macro& M = db.macros[o.diode];
  const int far = o.maxDistance > 0 ? o.maxDistance : 15 * db.rowHeight();
  std::set<int> fill;
  for (auto& i : db.insts) if (!i.dead && db.mac(i).isFiller() && i.src == Src::DIST) fill.insert(i.macro);
  if (!fill.empty()) removeFillers(db);
  Gaps gaps(db);
  int diodes = 0, noRoom = 0;
  std::set<int> tried;  // gates that have a diode
  DrtOptions ro = o.route;
  ro.verbose = false;
  // Long wires: near its gates the net changes to the layer above, so that the wire is not connected to
  // them while its own layer is made. When that did not work out, the area gets larger. False when there
  // is no such layer or after three attempts.
  std::map<std::pair<int, int>, int> attempts;  // by first gate and level
  auto hop = [&](const AntennaViolation& x) {
    const Layer& L = db.tech.layers[x.layer];
    Net& N = db.nets[x.net];
    const bool clk = N.use == Use::CLOCK && ro.clkMaxLevel > 0;
    const int top = clk ? ro.clkMaxLevel : ro.maxLevel > 0 ? ro.maxLevel : db.tech.numRouting();
    if (!L.isRouting() || L.level >= top || x.pins.empty()) return false;
    int& k = attempts[{x.pins[0], L.level}];
    if (k == 3) return false;
    const int grow = 2 * db.rowHeight() * k++;
    DrtOptions::Fence f{x.pins[0], L.level, {}};
    std::vector<LShape> ps;
    for (int p : x.pins) {
      ps.clear();
      db.pinShapes(p, ps);
      Rect r = Rect::empty();
      for (auto& q : ps) r.merge(q.r);
      f.area.push_back(r.bloat(grow));
    }
    if (N.guides.empty()) N.guidesPartial = true;
    for (auto& r : f.area) for (int l : {L.level, L.level + 1}) N.guides.push_back({db.tech.routing[l], r.bloat(3 * db.rowHeight())});
    auto& have = ro.fences[x.net];
    have.erase(std::remove_if(have.begin(), have.end(), [&](const DrtOptions::Fence& q) { return q.id == f.id && q.maxLevel == f.maxLevel; }), have.end());
    have.push_back(std::move(f));
    return true;
  };
  for (int it = 0; it < o.iterations && !v.empty(); it++) {
    std::set<int> nets;
    int added = 0, moved = 0;
    for (auto& x : v) {
      // Is one more diode enough?
      const double lim = limitFor(db.tech.layers[x.layer], x.diff + M.terms[o.term].antDiff);
      if (lim > 0 && x.ratio > lim * (1 - o.margin) && hop(x)) { nets.insert(x.net); moved++; continue; }
      // One diode per piece, at the gate with the closest free place that has none so far.
      Point at, bestAt;
      Orient or1 = Orient::N, bestO = Orient::N;
      int64_t bd = INT64_MAX;
      int pin = -1;
      for (int pass = 0; pass < 2 && pin < 0; pass++)
        for (int p : x.pins) {
          if (pass == 0 && tried.count(p)) continue;
          Point c = db.pinLoc(p);
          if (!gaps.closest(c, M.w, far, at, or1)) continue;
          int64_t d = manhattan(Point(at.x + M.w / 2, at.y + M.h / 2), c);
          if (d < bd) { bd = d; bestAt = at; bestO = or1; pin = p; }
        }
      if (pin < 0) {
        if (hop(x)) { nets.insert(x.net); moved++; } else noRoom++;
        continue;
      }
      tried.insert(pin);
      int id = db.addInst(db.uniqueInstName("ANTENNA_"), o.diode);
      Inst& I = db.insts[id];
      I.x = bestAt.x;
      I.y = bestAt.y;
      I.o = bestO;
      I.stat = PStat::PLACED;
      I.src = Src::TIMING;
      gaps.take(db.instBox(id));
      db.connect(I.pins[o.term], x.net);
      nets.insert(x.net);
      added++;
      // The way from the gate to the diode belongs to the routing region.
      Net& N = db.nets[x.net];
      if (N.guides.empty()) N.guidesPartial = true;
      Rect r = Rect::empty();
      r.merge(db.pinLoc(pin));
      r.merge(db.pinLoc(I.pins[o.term]));
      r = r.bloat(db.rowHeight());
      for (size_t l = 1; l < db.tech.routing.size() && l <= 4; l++) N.guides.push_back({db.tech.routing[l], r});
    }
    if (!added && !moved) break;
    diodes += added;
    if (added) connectNewCells(db, pdn());
    ro.nets.assign(nets.begin(), nets.end());
    detailedRoute(db, ro);
    v = checkAntennas(db, nullptr, o.margin);
    out("  round %d: %d diodes, %d layer changes, %d nets rerouted, %d antenna violations left", it + 1, added, moved, (int)ro.nets.size(), (int)v.size());
  }
  if (!fill.empty()) placeFillers(db, std::vector<int>(fill.begin(), fill.end()), "FILLER_");
  db.placeRev++;
  if (noRoom) warn("ANT", 4, "%d gates have no free place for a diode close by", noRoom);
  const int left = o.margin > 0 ? (int)checkAntennas(db).size() : (int)v.size();
  info("ANT", 5, "repair_antennas: %d violations%s, inserted %d diodes, changed the layer of %d long wires, %d violations left, %.1fs", first, margin.c_str(), diodes, (int)attempts.size(), left, tm.sec());
  metric("antenna_diodes", diodes);
  metric("antenna_layer_changes", (double)attempts.size());
  metric("antenna_violations", left);
  return left;
}

}  // namespace hue

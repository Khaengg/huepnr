// IO pin placement on the die boundary.
#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <set>

#include "fp/fp.h"
#include "util/log.h"

namespace hue {

Rect ioPinShape(const Db& db, int layer, int edge, int pos) {
  const Layer& L = db.tech.layers[layer];
  int g = std::max(1, db.tech.mfgGrid);
  int w = L.width;
  int len = std::max(2 * w, L.minArea > 0 ? (int)((L.minArea + w - 1) / w) : 0);
  len = (len + g - 1) / g * g;
  const Rect& d = db.die;
  int h = w / 2;
  switch (edge) {
    case 0: return Rect(pos - h, d.ly, pos - h + w, d.ly + len);
    case 1: return Rect(pos - h, d.hy - len, pos - h + w, d.hy);
    case 2: return Rect(d.lx, pos - h, d.lx + len, pos - h + w);
    default: return Rect(d.hx - len, pos - h, d.hx, pos - h + w);
  }
}

void placeOnePin(Db& db, int port, int layer, Point at, int w, int h) {
  Port& P = db.ports[port];
  P.layer = layer;
  P.box = Rect(at.x - w / 2, at.y - h / 2, at.x - w / 2 + w, at.y - h / 2 + h);
  P.placed = P.fixed = true;
  db.placeRev++;
}

// Shortest augmenting path assignment (rows <= columns). cost(i, j) < 0 marks a forbidden pair.
static std::vector<int> assign(int n, int m, const std::vector<float>& c) {
  const double INF = 1e18;
  std::vector<double> u(n + 1, 0), v(m + 1, 0);
  std::vector<int> p(m + 1, 0), way(m + 1, 0);
  for (int i = 1; i <= n; i++) {
    p[0] = i;
    int j0 = 0;
    std::vector<double> minv(m + 1, INF);
    std::vector<char> used(m + 1, 0);
    do {
      used[j0] = 1;
      int i0 = p[j0], j1 = -1;
      double delta = INF;
      for (int j = 1; j <= m; j++) {
        if (used[j]) continue;
        float cc = c[(size_t)(i0 - 1) * m + j - 1];
        double cur = (cc < 0 ? 1e12 : cc) - u[i0] - v[j];
        if (cur < minv[j]) { minv[j] = cur; way[j] = j0; }
        if (minv[j] < delta) { delta = minv[j]; j1 = j; }
      }
      for (int j = 0; j <= m; j++) if (used[j]) { u[p[j]] += delta; v[j] -= delta; } else minv[j] -= delta;
      j0 = j1;
    } while (p[j0]);
    do { int j1 = way[j0]; p[j0] = p[j1]; j0 = j1; } while (j0);
  }
  std::vector<int> r(n, -1);
  for (int j = 1; j <= m; j++) if (p[j]) r[p[j] - 1] = j - 1;
  return r;
}

void placePins(Db& db, const PinOptions& o) {
  if (db.die.w() <= 0) fail("FP", 30, "create the floorplan before placing pins");
  const Layer &H = db.tech.layers[o.horLayer], &V = db.tech.layers[o.verLayer];
  if (!H.isRouting() || !H.horizontal) fail("FP", 31, "%s is not a horizontal routing layer", H.name.c_str());
  if (!V.isRouting() || V.horizontal) fail("FP", 32, "%s is not a vertical routing layer", V.name.c_str());
  const TrackGrid *th = db.prefTracks(o.horLayer), *tv = db.prefTracks(o.verLayer);
  if (!th || !tv) fail("FP", 33, "make_tracks has to run before place_pins");
  struct Slot { int edge, pos; };
  std::vector<Slot> slots;  // counter-clockwise from the lower left corner
  int corner = o.cornerAvoid >= 0 ? o.cornerAvoid : std::min(db.toDbu(1.0) , std::min(db.die.w(), db.die.h()) / 20);
  std::vector<Rect> pre;  // fixed pins and power shapes on the pin layers
  for (auto& P : db.ports) if (!P.dead && P.placed && (P.fixed || isPG(P.use))) { pre.push_back(P.box); for (auto& s : P.extra) if (s.layer == o.horLayer || s.layer == o.verLayer) pre.push_back(s.r); }
  for (auto& n : db.nets) if (!n.dead) for (auto& s : n.swires) if (s.layer == o.horLayer || s.layer == o.verLayer) pre.push_back(s.r);
  auto edgeSlots = [&](int edge, const TrackGrid* t, int lo, int hi, bool rev) {
    std::vector<Slot> v;
    const Layer& L = db.tech.layers[t->layer];
    int gap = L.spacingFor(L.width, 0);
    for (int k = 0; k < t->count; k += std::max(1, o.minTracks)) {
      int p = t->start + k * t->step;
      if (p < lo + corner || p > hi - corner) continue;
      Rect r = ioPinShape(db, t->layer, edge, p).bloat(gap);
      bool bad = false;
      for (auto& q : pre) if (q.overlaps(r)) { bad = true; break; }
      for (auto& q : o.exclude) if (q.edge == edge && p >= q.lo && p <= q.hi) bad = true;
      if (!bad) v.push_back({edge, p});
    }
    if (rev) std::reverse(v.begin(), v.end());
    slots.insert(slots.end(), v.begin(), v.end());
  };
  edgeSlots(0, tv, db.die.lx, db.die.hx, false);
  edgeSlots(3, th, db.die.ly, db.die.hy, false);
  edgeSlots(1, tv, db.die.lx, db.die.hx, true);
  edgeSlots(2, th, db.die.ly, db.die.hy, true);
  std::vector<int> pins;
  for (size_t i = 0; i < db.ports.size(); i++) if (!db.ports[i].dead && !isPG(db.ports[i].use) && !db.ports[i].fixed) pins.push_back((int)i);
  if (pins.empty()) return;
  if (slots.size() < pins.size()) fail("FP", 34, "%d pins do not fit on %d boundary positions; use a larger die, more layers or a smaller -min_distance", (int)pins.size(), (int)slots.size());
  auto put = [&](int port, const Slot& s) {
    Port& P = db.ports[port];
    P.layer = s.edge < 2 ? o.verLayer : o.horLayer;
    P.box = ioPinShape(db, P.layer, s.edge, s.pos);
    P.placed = true;
  };
  auto ptOf = [&](const Slot& s) { return ioPinShape(db, s.edge < 2 ? o.verLayer : o.horLayer, s.edge, s.pos).center(); };
  // Bounding box of the other pins of each net.
  std::vector<Rect> box(pins.size());
  bool placed = false;
  for (size_t i = 0; i < pins.size(); i++) {
    box[i] = Rect::empty();
    int n = db.pins[db.ports[pins[i]].pin].net;
    if (n < 0) continue;
    for (int q : db.nets[n].pins) if (db.pins[q].inst >= 0 && db.pinPlaced(q)) { box[i].merge(db.pinLoc(q)); placed = true; }
  }
  std::map<int, const PinRegion*> reg;
  for (auto& r : o.regions) for (int p : r.ports) reg[p] = &r;
  auto allowed = [&](int port, const Slot& s) {
    auto it = reg.find(port);
    return it == reg.end() || (it->second->edge == s.edge && s.pos >= it->second->lo && s.pos <= it->second->hi);
  };
  if (!placed || o.random) {
    // No cells yet: spread the pins evenly in port order, honouring the regions first.
    std::vector<char> used(slots.size(), 0);
    std::vector<int> freeP;
    std::map<const PinRegion*, std::vector<int>> rp;
    for (int p : pins) { auto it = reg.find(p); if (it != reg.end()) rp[it->second].push_back(p); else freeP.push_back(p); }
    auto spread = [&](const std::vector<int>& ps, const std::vector<int>& sl) {
      if (ps.size() > sl.size()) fail("FP", 35, "a pin region has %d positions for %d pins", (int)sl.size(), (int)ps.size());
      for (size_t i = 0; i < ps.size(); i++) { int s = sl[(size_t)((i + 0.5) * sl.size() / ps.size())]; used[s] = 1; put(ps[i], slots[s]); }
    };
    for (auto& r : rp) {
      std::vector<int> sl;
      for (size_t s = 0; s < slots.size(); s++) if (!used[s] && allowed(r.second[0], slots[s])) sl.push_back((int)s);
      spread(r.second, sl);
    }
    if (o.random) { std::mt19937 g(42); std::shuffle(freeP.begin(), freeP.end(), g); }
    std::vector<int> sl;
    for (size_t s = 0; s < slots.size(); s++) if (!used[s]) sl.push_back((int)s);
    spread(freeP, sl);
    info("FP", 36, "placed %d pins evenly on %d positions", (int)pins.size(), (int)slots.size());
  } else {
    int n = (int)pins.size(), m = (int)slots.size();
    // Thin out the positions when the problem is large.
    std::vector<int> cand;
    int keep = std::max(4 * n, 2500);
    if (m > keep) { for (int k = 0; k < keep; k++) cand.push_back((int)((int64_t)k * m / keep)); } else for (int s = 0; s < m; s++) cand.push_back(s);
    m = (int)cand.size();
    std::vector<Point> sp(m);
    for (int j = 0; j < m; j++) sp[j] = ptOf(slots[cand[j]]);
    auto cost = [&](int i, int j) -> float {
      if (!allowed(pins[i], slots[cand[j]])) return -1;
      const Rect& b = box[i];
      if (b.isEmpty()) return 0;
      float dx = (float)std::max({0, b.lx - sp[j].x, sp[j].x - b.hx}), dy = (float)std::max({0, b.ly - sp[j].y, sp[j].y - b.hy});
      return dx + dy;
    };
    std::vector<int> r;
    if ((double)n * m <= 6e6) {
      std::vector<float> c((size_t)n * m);
      for (int i = 0; i < n; i++) for (int j = 0; j < m; j++) c[(size_t)i * m + j] = cost(i, j);
      r = assign(n, m, c);
    } else {
      // Greedy with the largest regret first is good enough for very large pin counts.
      r.assign(n, -1);
      std::vector<char> used(m, 0);
      for (int i = 0; i < n; i++) {
        float b = 1e30f;
        for (int j = 0; j < m; j++) { float c = used[j] ? -1 : cost(i, j); if (c >= 0 && c < b) { b = c; r[i] = j; } }
        if (r[i] < 0) fail("FP", 37, "no position left for pin %s", db.ports[pins[i]].name.c_str());
        used[r[i]] = 1;
      }
    }
    for (int i = 0; i < n; i++) {
      if (r[i] < 0 || cost(i, r[i]) < 0) fail("FP", 37, "no position left for pin %s", db.ports[pins[i]].name.c_str());
      put(pins[i], slots[cand[r[i]]]);
    }
    int64_t w = 0;
    for (int i : pins) { int nn = db.pins[db.ports[i].pin].net; if (nn >= 0) w += db.hpwl(nn); }
    info("FP", 38, "placed %d pins, HPWL of the IO nets %.1f um", n, db.toUm(w));
  }
  db.placeRev++;
}

}  // namespace hue

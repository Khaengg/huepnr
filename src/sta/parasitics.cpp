#include "sta/parasitics.h"

#include "grt/steiner.h"

namespace hue {

double Parasitics::layerR(const Layer& L, const Tech& T) {
  if (L.rPerUm >= 0) return L.rPerUm * 1e-3;
  double w = (double)L.width / T.dbu;
  return w > 0 ? L.rPerSq / w * 1e-3 : 0;
}
double Parasitics::layerC(const Layer& L, const Tech& T) {
  if (L.cPerUm >= 0) return L.cPerUm;
  return L.cArea * (double)L.width / T.dbu + 2 * L.cEdge;
}
double Parasitics::viaR(const Layer& cut) { return cut.cutRes * 1e-3; }

void Parasitics::setDefaultWireRc() {
  // Average over the thin routing layers above the first one.
  Tech& T = db_.tech;
  double r = 0, c = 0;
  int n = 0, top = T.numRouting();
  int minW = INT32_MAX;
  for (int l = 2; l <= top; l++) minW = std::min(minW, T.rl(l).width);
  for (int l = 2; l <= top; l++) {
    const Layer& L = T.rl(l);
    if (L.width > 2.5 * minW) continue;
    r += layerR(L, T);
    c += layerC(L, T);
    n++;
  }
  if (n == 0) return;
  if (!userSignal) { signal.r = r / n; signal.c = c / n; }
  if (!userClock) { clock.r = r / n; clock.c = c / n; }
}

void Parasitics::setTree(int net, RcTree t) {
  if ((int)trees_.size() <= net) { trees_.resize(db_.nets.size()); valid_.resize(db_.nets.size(), 0); }
  trees_[net] = std::move(t);
  valid_[net] = 1;
}

const RcTree& Parasitics::tree(int net) {
  if (trees_.size() < db_.nets.size()) { trees_.resize(db_.nets.size()); valid_.resize(db_.nets.size(), 0); }
  if (!valid_[net]) {
    RcTree& t = trees_[net];
    t.clear();
    if (mode == GLOBAL || mode == EXTRACTED) {
      if (!builder || !builder(net, t)) { t.clear(); estimate(net, t, db_.nets[net].use == Use::CLOCK ? clock : signal); }
    } else if (mode == PLACEMENT) estimate(net, t, db_.nets[net].use == Use::CLOCK ? clock : signal);
    valid_[net] = 1;
  }
  return trees_[net];
}

// The capacitance grows by the usage above the nominal one. This line fits extracted nets of six
// designs on two technologies within 12 to 14% (standard deviation per net).
double Crowding::factor(const Point& a, const Point& b) const {
  if (use.empty()) return 1;
  auto line = [&](Point p, Point q) {
    int n = (int)std::min<int64_t>(64, 1 + manhattan(p, q) / std::max(1, tile));
    double s = 0;
    for (int i = 0; i < n; i++) s += at(Point(p.x + (int)((q.x - p.x) * (i + 0.5) / n), p.y + (int)((q.y - p.y) * (i + 0.5) / n)));
    return s / n;
  };
  double dx = std::abs(a.x - b.x), dy = std::abs(a.y - b.y);
  if (dx + dy == 0) return 1 + at(a) - kNominal;
  const Point c(b.x, a.y), d(a.x, b.y);  // the two corners
  double u = 0.5 * (dx * (line(a, c) + line(d, b)) + dy * (line(c, b) + line(a, d))) / (dx + dy);
  return 1 + u - kNominal;
}

WireRc Parasitics::wireOf(int net) const {
  const Net& n = db_.nets[net];
  WireRc w = n.use == Use::CLOCK ? clock : signal;
  double s = 0;
  int k = 0;
  for (int p : n.pins) { if (!db_.pinPlaced(p)) continue; s += crowd.at(db_.pinLoc(p)); if (++k == 32) break; }
  if (k) w.c *= 1 + s / k - Crowding::kNominal;
  return w;
}

bool Parasitics::estimate(int net, RcTree& t, const WireRc& w, double routed, double via) const {
  const Net& n = db_.nets[net];
  size_t np = n.pins.size();
  if (np < 2) return true;
  std::vector<Point> pts(np);
  int drv = db_.netDriver(net), di = 0;
  for (size_t i = 0; i < np; i++) {
    if (!db_.pinPlaced(n.pins[i])) return false;
    pts[i] = db_.pinLoc(n.pins[i]);
    if (n.pins[i] == drv) di = (int)i;
  }
  std::swap(pts[0], pts[di]);
  SteinerTree s = steinerTree(pts);
  std::vector<int> ord = s.topoOrder(), id(s.pts.size(), -1);
  double um = 1.0 / db_.tech.dbu, sl = s.length() * um;
  if (sl > 0 && routed > sl) um *= std::min(3.0, routed / sl);
  int root = t.addNode(-1, 0, 0), first = via > 0 ? t.addNode(root, via, 0) : root;
  for (int v : ord) {
    if (s.parent[v] < 0) { id[v] = first; continue; }
    const Point &a = s.pts[v], &b = s.pts[s.parent[v]];
    double len = manhattan(a, b) * um, cc = len * w.c * crowd.factor(a, b) / 2;
    t.c[id[s.parent[v]]] += (float)cc;
    id[v] = t.addNode(id[s.parent[v]], len * w.r, cc);
  }
  t.pinNode.resize(np);
  for (size_t i = 0; i < np; i++) t.pinNode[i] = via > 0 ? (i == 0 ? root : t.addNode(id[i], via, 0)) : id[i];
  std::swap(t.pinNode[0], t.pinNode[di]);
  return true;
}

}  // namespace hue

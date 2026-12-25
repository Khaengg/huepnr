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
      if (!builder || !builder(net, t)) { t.clear(); estimate(net, t); }
    } else if (mode == PLACEMENT) estimate(net, t);
    valid_[net] = 1;
  }
  return trees_[net];
}

void Parasitics::estimate(int net, RcTree& t) {
  const Net& n = db_.nets[net];
  size_t np = n.pins.size();
  if (np < 2) return;
  std::vector<Point> pts(np);
  int drv = db_.netDriver(net), di = 0;
  for (size_t i = 0; i < np; i++) {
    if (!db_.pinPlaced(n.pins[i])) return;
    pts[i] = db_.pinLoc(n.pins[i]);
    if (n.pins[i] == drv) di = (int)i;
  }
  std::swap(pts[0], pts[di]);
  SteinerTree s = steinerTree(pts);
  std::vector<int> ord = s.topoOrder(), id(s.pts.size(), -1);
  const WireRc& w = n.use == Use::CLOCK ? clock : signal;
  double um = 1.0 / db_.tech.dbu;
  for (int v : ord) {
    if (s.parent[v] < 0) { id[v] = t.addNode(-1, 0, 0); continue; }
    double len = manhattan(s.pts[v], s.pts[s.parent[v]]) * um;
    double cc = len * w.c / 2;
    t.c[id[s.parent[v]]] += (float)cc;
    id[v] = t.addNode(id[s.parent[v]], len * w.r, cc);
  }
  t.pinNode.resize(np);
  for (size_t i = 0; i < np; i++) t.pinNode[i] = id[i];
  std::swap(t.pinNode[0], t.pinNode[di]);
}

}  // namespace hue

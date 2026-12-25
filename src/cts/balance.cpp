// Timing and fine balancing of a clock tree before its buffers go into the design. The delays follow
// the timing engine: effective capacitance for the buffers, a ramp through one pole for the wires.
#include <algorithm>
#include <cmath>
#include <functional>

#include "cts/cts.h"
#include "grt/steiner.h"

namespace hue {

ClockTree::Wire ClockTree::wireOf(const std::vector<int>& kids, Point from) const {
  std::vector<Point> p = {from};
  for (int i : kids) p.push_back(nodes_[i].at);
  const SteinerTree t = steinerTree(p);  // like the wire estimate and the router
  const std::vector<int> ord = t.topoOrder();
  const WireRc& w = sta_.par.clock;
  const double um = 1.0 / db_.tech.dbu;
  const size_t n = t.pts.size();
  std::vector<double> c(n, 0), r(n, 0), el(n, 0), m2(n, 0);
  for (size_t i = 0; i < kids.size(); i++) c[i + 1] = nodes_[kids[i]].cap;
  for (int k : ord) if (t.parent[k] >= 0) {
    const double len = manhattan(t.pts[k], t.pts[t.parent[k]]) * um;
    const double half = 0.5 * len * w.c * sta_.par.crowd.factor(t.pts[k], t.pts[t.parent[k]]);
    c[k] += half;
    c[t.parent[k]] += half;
    r[k] = len * w.r;
  }
  // The pi model has the same first three moments at the driver as the tree.
  auto sumUp = [&](std::vector<double>& v) { for (size_t i = ord.size(); i-- > 0;) if (t.parent[ord[i]] >= 0) v[t.parent[ord[i]]] += v[ord[i]]; };
  std::vector<double> d = c, cs(n);
  sumUp(d);
  for (int k : ord) if (t.parent[k] >= 0) el[k] = el[t.parent[k]] + r[k] * d[k];
  double y2 = 0, y3 = 0;
  for (size_t i = 0; i < n; i++) { cs[i] = c[i] * el[i]; y2 += cs[i]; }
  sumUp(cs);
  for (int k : ord) if (t.parent[k] >= 0) m2[k] = m2[t.parent[k]] + r[k] * cs[k];
  for (size_t i = 0; i < n; i++) y3 += c[i] * m2[i];
  Wire x;
  x.pi.c = x.pi.c1 = d[0];
  if (y2 > 0 && y3 > 0) {
    x.pi.c2 = std::min(d[0], y2 * y2 / y3);
    x.pi.c1 = d[0] - x.pi.c2;
    x.pi.r = y3 * y3 / (y2 * y2 * y2);
  }
  x.elmore.assign(el.begin() + 1, el.begin() + 1 + kids.size());
  return x;
}

// Delay of the rising edge through a cell and the slew of both edges behind it.
double ClockTree::drive(const LibCell& lc, int port, const PiLoad& w, const double in[2], double out[2]) const {
  double d = 0;
  out[RISE] = out[FALL] = 0;
  for (int ai : lc.arcsTo[port]) {
    const LibArc& a = lc.arcs[ai];
    if (isCheckArc(a.type) || a.type == ArcType::PRESET || a.type == ArcType::CLEAR) continue;
    for (int rf = 0; rf < 2; rf++) {
      if (a.delay[rf].empty()) continue;
      double x, y;
      sta_.gateDelay(lc, a, rf, in[rf], w, span_, x, y);
      if (rf == RISE) d = std::max(d, x);
      out[rf] = std::max(out[rf], y);
    }
  }
  return d;
}

// The same for whatever drives the net: a cell of the design, or the driving cell of a port, of which
// only the part of the delay that the load causes counts.
double ClockTree::sourceDelay(int net, const PiLoad& w, double out[2]) const {
  const int drv = db_.netDriver(net), di = db_.pins[drv].inst;
  out[RISE] = out[FALL] = 0;
  int p = -1;
  double s = slew_, none[2];
  const LibCell* lc = di >= 0 ? sta_.cell(di) : sta_.drivingCell(drv, p, s);
  if (di >= 0 && lc) p = sta_.portOfPin(drv);
  if (!lc || p < 0) return 0;
  const double in[2] = {s, s};
  if (di >= 0) return drive(*lc, p, w, in, out);
  const double d = drive(*lc, p, {w.c, w.c, 0, 0}, in, out);
  return d - drive(*lc, p, PiLoad(), in, none);
}

// While a tree is timed, the source of the net is a node of its own that drives the top nodes.
void ClockTree::open(int net, const std::vector<int>& top) {
  net_ = net;
  src_ = (int)nodes_.size();
  nodes_.emplace_back();
  nodes_[src_].kids = top;
  nodes_[src_].at = db_.pinLoc(db_.netDriver(net));
  wire_.assign(nodes_.size(), Wire());
  span_ = sta_.slewSpan();
  for (std::vector<int> st = {src_}; !st.empty();) {
    const int i = st.back();
    st.pop_back();
    wire_[i] = wireOf(nodes_[i].kids, nodes_[i].at);
    for (int k : nodes_[i].kids) if (nodes_[k].buf >= 0) st.push_back(k);
  }
}

std::vector<int> ClockTree::close() {
  std::vector<int> top = std::move(nodes_[src_].kids);
  nodes_.pop_back();
  wire_.pop_back();
  return top;
}

// Latency of all registers. False when a buffer drives too much or a slew is above the target.
bool ClockTree::timeTree(double& lo, double& hi) {
  lo = 1e30;
  hi = -1e30;
  seen_.resize(nodes_.size());
  bool ok = true;
  struct Job { int node; double t, slew[2]; };
  std::vector<Job> st = {{src_, 0, {0, 0}}};
  while (!st.empty()) {
    const Job j = st.back();
    st.pop_back();
    const Node& n = nodes_[j.node];
    const Wire& x = wire_[j.node];
    double s[2] = {0, 0}, d;
    if (j.node == src_) d = sourceDelay(net_, x.pi, s);
    else {
      const LibCell& lc = *bufs_[n.buf].lc;
      const double mc = lc.ports[lc.bufOut].maxCap;
      d = drive(lc, lc.bufOut, x.pi, j.slew, s);
      ok &= mc <= 0 || x.pi.c <= mc;
    }
    double first = 1e30, last = -1e30;
    for (size_t k = 0; k < n.kids.size(); k++) {
      const Node& q = nodes_[n.kids[k]];
      double dw[2], sw[2];
      for (int rf = 0; rf < 2; rf++) Sta::wireRamp(x.elmore[k], s[rf], span_, dw[rf], sw[rf]);
      const double t = j.t + d + dw[RISE];
      if (j.node != src_) ok &= std::max(sw[RISE], sw[FALL]) <= 1.1 * slew_;
      if (q.buf >= 0) { st.push_back({n.kids[k], t, {sw[RISE], sw[FALL]}}); continue; }
      first = std::min(first, t + q.latMin);
      last = std::max(last, t + q.lat);
    }
    seen_[j.node] = {first, last};
    lo = std::min(lo, first);
    hi = std::max(hi, last);
  }
  return ok;
}

// The tree starts in its middle and the port is at the edge. When the cell outside is too weak for the
// wire between them, one more buffer on the way is faster.
bool ClockTree::sourceBuffer(int net, std::vector<int>& top) {
  open(net, top);
  double lo, hi;
  timeTree(lo, hi);
  double best = hi - 0.05 * stage_;
  const Point a = nodes_[src_].at, z = nodes_[top[0]].at;
  const int id = (int)nodes_.size();
  Node n, keep;
  n.level = nodes_[top[0]].level + 1;
  n.kids = top;
  nodes_.push_back(n);
  wire_.emplace_back();
  nodes_[src_].kids = {id};
  for (double f : {0.0, 0.1, 0.2, 0.3, 0.5, 0.7}) {
    n.at = Point((int)(a.x + f * (z.x - a.x)), (int)(a.y + f * (z.y - a.y)));
    const Wire rest = wireOf(top, n.at);
    for (size_t b = 0; b < bufs_.size(); b++) {
      n.buf = (int)b;
      n.cap = bufs_[b].cin;
      nodes_[id] = n;
      wire_[id] = rest;
      wire_[src_] = wireOf({id}, a);
      timeTree(lo, hi);
      if (hi < best) { best = hi; keep = n; keep.lat = hi; keep.latMin = lo; }
    }
  }
  nodes_.pop_back();
  wire_.pop_back();
  nodes_[src_].kids = top;
  close();
  if (keep.buf < 0) return false;
  nodes_.push_back(keep);
  top = {(int)nodes_.size() - 1};
  return true;
}

// Tries small changes around the earliest and the latest group of registers until none helps: other
// buffer sizes and places, registers that move to a neighbouring group, another buffer in front.
void ClockTree::balance(int net, std::vector<int>& top) {
  open(net, top);
  std::vector<int> bufs, leaves, parent(nodes_.size(), -1);
  size_t limit = 30;  // registers per group
  for (std::vector<int> st = {src_}; !st.empty();) {
    const int i = st.back();
    st.pop_back();
    bool regs = false;
    for (int k : nodes_[i].kids) { parent[k] = i; if (nodes_[k].buf >= 0) st.push_back(k); else regs = true; }
    if (i == src_) continue;
    bufs.push_back(i);
    if (regs) { leaves.push_back(i); limit = std::max(limit, nodes_[i].kids.size()); }
  }
  double lo, hi, mean = 0;
  // Mostly the spread of the arrival times, in a form in which every early or late group counts, plus a
  // share of the latency.
  auto cost = [&](bool& ok) {
    ok = timeTree(lo, hi);
    mean = 0;
    for (int k : leaves) mean += 0.5 * (seen_[k][0] + seen_[k][1]) / leaves.size();
    double p = 0;
    for (int k : leaves) for (double t : seen_[k]) p += std::pow((t - mean) / stage_, 8);
    return 2 * stage_ * std::pow(p / (2 * leaves.size()), 0.125) + 0.2 * hi;
  };
  bool legal = true;
  double now = leaves.size() > 1 ? cost(legal) : 0;
  std::vector<char> stuck(nodes_.size(), 0);
  int tries = 0;
  while (leaves.size() > 1 && legal && tries < 20000) {
    // The group farthest from the average for which nothing failed yet.
    cost(legal);
    int b = -1;
    double far = 0.03 * stage_;
    for (int k : leaves) if (!stuck[k]) {
      const double d = std::max(mean - seen_[k][0], seen_[k][1] - mean);
      if (d > far) { far = d; b = k; }
    }
    if (b < 0) break;
    const bool late = seen_[b][1] - mean > mean - seen_[b][0];
    const int up = parent[b];
    double best = now - 0.002 * stage_;
    std::vector<std::pair<int, Node>> keep;
    std::vector<std::pair<int, Wire>> keepW;
    // Tries a change of the nodes in touched; the wires behind the nodes in stages follow.
    auto attempt = [&](const std::vector<int>& touched, const std::vector<int>& stages, const std::function<void()>& change) {
      std::vector<std::pair<int, Node>> was;
      std::vector<std::pair<int, Wire>> wasW;
      for (int i : touched) was.emplace_back(i, nodes_[i]);
      change();
      for (int i : stages) { wasW.emplace_back(i, std::move(wire_[i])); wire_[i] = wireOf(nodes_[i].kids, nodes_[i].at); }
      bool ok;
      const double c = cost(ok);
      tries++;
      if (ok && c < best) {
        best = c;
        keep.clear();
        keepW.clear();
        for (int i : touched) keep.emplace_back(i, nodes_[i]);
        for (int i : stages) keepW.emplace_back(i, wire_[i]);
      }
      for (auto& x : was) nodes_[x.first] = std::move(x.second);
      for (auto& x : wasW) wire_[x.first] = std::move(x.second);
    };
    auto move = [&](int k, int from, int to) {
      auto& f = nodes_[from].kids;
      f.erase(std::find(f.begin(), f.end(), k));
      nodes_[to].kids.push_back(k);
    };
    auto closest = [&](const std::vector<int>& v, int count) {
      std::vector<std::pair<int, int>> d;
      for (int k : v) d.emplace_back(manhattan(nodes_[k].at, nodes_[b].at), k);
      std::sort(d.begin(), d.end());
      if ((int)d.size() > count) d.resize(count);
      return d;
    };
    for (int x : {b, up}) {
      if (x == src_) continue;
      for (size_t s = 0; s < bufs_.size(); s++)
        if ((int)s != nodes_[x].buf) attempt({x}, {parent[x]}, [&] { nodes_[x].buf = (int)s; nodes_[x].cap = bufs_[s].cin; });
      Rect r = Rect::empty();
      for (int k : nodes_[x].kids) r.merge(nodes_[k].at);
      const int step = std::max((int)(2 * db_.tech.dbu), (r.w() + r.h()) / 10);
      for (int m : {1, 3})
        for (Point v : {Point(1, 0), Point(-1, 0), Point(0, 1), Point(0, -1)})
          attempt({x}, {x, parent[x]}, [&] { nodes_[x].at = Point(nodes_[x].at.x + v.x * m * step, nodes_[x].at.y + v.y * m * step); });
    }
    std::vector<int> others;
    for (int k : leaves) if (k != b) others.push_back(k);
    for (auto& q : closest(others, 4)) {
      const int from = late ? b : q.second, to = late ? q.second : b;
      if (nodes_[from].kids.size() < 2 || nodes_[to].kids.size() >= limit) continue;
      std::vector<std::pair<int, int>> pick;
      for (int k : nodes_[from].kids) if (nodes_[k].buf < 0) pick.emplace_back(manhattan(nodes_[k].at, nodes_[to].at) - manhattan(nodes_[k].at, nodes_[from].at), k);
      std::sort(pick.begin(), pick.end());
      for (size_t i = 0; i < pick.size() && i < 4; i++) attempt({from, to}, {from, to}, [&] { move(pick[i].second, from, to); });
    }
    if (up != src_ && nodes_[up].kids.size() > 1) {
      others.clear();
      for (int k : bufs) if (k != up && nodes_[k].level == nodes_[up].level) others.push_back(k);
      for (auto& q : closest(others, 3)) attempt({up, q.second}, {up, q.second}, [&] { move(b, up, q.second); });
    }
    if (keep.empty()) { stuck[b] = 1; continue; }
    for (auto& x : keep) {
      nodes_[x.first] = std::move(x.second);
      for (int k : nodes_[x.first].kids) parent[k] = x.first;
    }
    for (auto& x : keepW) wire_[x.first] = std::move(x.second);
    now = best;
    std::fill(stuck.begin(), stuck.end(), 0);
  }
  timeTree(lo, hi);
  netLat_[net] = hi;
  netLatMin_[net] = lo;
  top = close();
}

}  // namespace hue

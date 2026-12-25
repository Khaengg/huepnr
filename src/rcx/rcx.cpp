#include "rcx/rcx.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <queue>
#include <sstream>
#include <unordered_map>

#include "util/log.h"
#include "util/parallel.h"

namespace hue {

// ---------------------------------------------------------------- rule file

void RcRules::load(const std::string& file) {
  std::istringstream in(readFile(file));
  std::string line;
  layers = 0;
  std::vector<Row>* cur = nullptr;
  while (std::getline(in, line)) {
    std::vector<std::string> w = splitWs(line);
    if (w.empty()) continue;
    if (w[0] == "LayerCount" && w.size() > 1) {
      layers = std::stoi(w[1]);
      t_.assign((size_t)(layers + 1) * (layers + 1) * (layers + 1), {});
      reach_.assign(layers + 1, 0);
    } else if (w[0] == "Metal" && w.size() >= 4 && layers > 0) {
      int m = std::stoi(w[1]), b = 0, u = 0;
      cur = nullptr;
      if (m > layers) continue;
      if (w[2] == "OVER" && w.size() == 4) b = std::stoi(w[3]);
      else if (w[2] == "UNDER" && w.size() == 4) u = std::stoi(w[3]);
      else if (w[2] == "OVER" && w.size() == 6 && w[4] == "UNDER") { b = std::stoi(w[3]); u = std::stoi(w[5]); }
      else continue;
      if (b > layers || u > layers) continue;
      cur = &t_[at(m, b, u)];
      cur->clear();
    } else if (w[0] == "DIST" || w[0] == "WIDTH") continue;
    else if (w[0] == "END") cur = nullptr;
    else if (cur && w.size() == 4) {
      Row r{std::stod(w[0]), std::stod(w[1]), std::stod(w[2])};
      if (!cur->empty() && r.dist < cur->back().dist) { cur = nullptr; continue; }  // a table for wider wires
      cur->push_back(r);
    }
  }
  if (layers == 0) fail("RCX", 1, "%s is not an extraction rule file", file.c_str());
  int n = 0;
  for (int m = 1; m <= layers; m++) for (int b = 0; b < m; b++) for (int u = 0; u <= layers; u++) {
    const auto& t = t_[at(m, b, u)];
    if (t.empty()) continue;
    n++;
    reach_[m] = std::max(reach_[m], t.back().dist);
  }
  info("RCX", 2, "%d layers, %d capacitance tables", layers, n);
}

const std::vector<RcRules::Row>* RcRules::find(int m, int b, int u) const {
  if (m > layers) return nullptr;
  for (auto [x, y] : {std::make_pair(b, u), std::make_pair(b, 0), std::make_pair(0, u), std::make_pair(0, 0)}) {
    const auto& t = t_[at(m, x, y)];
    if (!t.empty()) return &t;
  }
  return nullptr;
}

// ---------------------------------------------------------------- capacitance of one straight piece

void Extractor::wireCap(int net, int layer, Point a, Point b, int width, double& ground, double& couple) const {
  const Tech& T = db_.tech;
  const Layer& L = T.layers[layer];
  const double um = 1.0 / T.dbu;
  bool hor = a.y == b.y;
  int lo = hor ? std::min(a.x, b.x) : std::min(a.y, b.y), hi = hor ? std::max(a.x, b.x) : std::max(a.y, b.y);
  int c = hor ? a.y : a.x, h = width / 2;
  ground = couple = 0;
  if (hi <= lo) return;
  if (!rules.loaded()) { ground = (hi - lo) * um * Parasitics::layerC(L, T); return; }
  const int m = L.level, reach = (int)(rules.reach(m) * T.dbu);
  auto rect = [&](int c0, int c1) { return hor ? Rect(lo, c0, hi, c1) : Rect(c0, lo, c1, hi); };
  struct Span { int lo, hi, v; };
  std::vector<Span> side[2], low, high;
  std::vector<int> cut = {lo, hi};
  auto add = [&](std::vector<Span>& v, const Rect& r, int val) {
    int x = std::max(lo, hor ? r.lx : r.ly), y = std::min(hi, hor ? r.hx : r.hy);
    if (x >= y) return;
    v.push_back({x, y, val});
    cut.push_back(x);
    cut.push_back(y);
  };
  const auto& S = shapes_.s[layer];
  shapes_.idx[layer].query(rect(c - h - reach, c + h + reach), [&](int i) {
    if (S[i].net == net) return;
    int s0 = hor ? S[i].r.ly : S[i].r.lx, s1 = hor ? S[i].r.hy : S[i].r.hx;
    if (s0 >= c + h) add(side[1], S[i].r, s0 - c - h);
    else if (s1 <= c - h) add(side[0], S[i].r, c - h - s1);
  });
  // The closest metal below and above, layer by layer until the piece is covered.
  auto cover = [&](std::vector<Span>& v, int from, int step) {
    int64_t open = hi - lo;
    for (int l = from; l >= 1 && l <= std::min(rules.layers, T.numRouting()) && open > 0; l += step) {
      int k = T.routing[l];
      const auto& Q = shapes_.s[k];
      size_t was = v.size();
      // The field of a crossing wire reaches past its edges; the tables assume a full plane of
      // wires, so each one stands for its whole track.
      const Layer& K = T.layers[k];
      const int grow = std::max(0, (K.pitch() - K.width) / 2);
      Rect q = rect(c - h, c + h);
      if (hor) { q.lx -= grow; q.hx += grow; } else { q.ly -= grow; q.hy += grow; }
      shapes_.idx[k].query(q, [&](int i) {
        Rect r = Q[i].r;
        int s0 = hor ? r.ly : r.lx, s1 = hor ? r.hy : r.hx;
        if (s0 >= c || s1 <= c) return;
        if (hor) { r.lx -= grow; r.hx += grow; } else { r.ly -= grow; r.hy += grow; }
        add(v, r, l);
      });
      if (v.size() == was) continue;
      std::vector<std::pair<int, int>> iv;
      for (auto& s : v) iv.emplace_back(s.lo, s.hi);
      std::sort(iv.begin(), iv.end());
      int64_t got = 0;
      int e = lo;
      for (auto& s : iv) { if (s.second <= e) continue; got += s.second - std::max(e, s.first); e = s.second; }
      open = hi - lo - got;
    }
  };
  cover(low, m - 1, -1);
  cover(high, m + 1, 1);
  std::sort(cut.begin(), cut.end());
  cut.erase(std::unique(cut.begin(), cut.end()), cut.end());
  for (size_t k = 0; k + 1 < cut.size(); k++) {
    int x = cut[k], y = cut[k + 1];
    double len = (y - x) * um;
    int below = 0, above = 0;
    for (auto& s : low) if (s.lo <= x && s.hi >= y) below = std::max(below, s.v);
    for (auto& s : high) if (s.lo <= x && s.hi >= y) above = above == 0 ? s.v : std::min(above, s.v);
    const std::vector<RcRules::Row>* t = rules.find(m, below, above);
    if (!t) { ground += len * Parasitics::layerC(L, T); continue; }
    for (int q = 0; q < 2; q++) {
      int d = INT32_MAX;
      for (auto& s : side[q]) if (s.lo <= x && s.hi >= y) d = std::min(d, s.v);
      double u = d == INT32_MAX ? 1e9 : d * um;
      size_t i = 0;
      while (i < t->size() && (*t)[i].dist < u) i++;
      double cc, cg;
      if (i == 0) { cc = (*t)[0].couple * std::min(3.0, (*t)[0].dist / std::max(1e-6, u)); cg = (*t)[0].ground; }
      else if (i == t->size()) { cc = d == INT32_MAX ? 0 : t->back().couple; cg = t->back().ground; }
      else {
        const auto &p = (*t)[i - 1], &n = (*t)[i];
        double f = (u - p.dist) / (n.dist - p.dist);
        cc = p.couple + f * (n.couple - p.couple);
        cg = p.ground + f * (n.ground - p.ground);
      }
      couple += len * cc;
      ground += len * cg;
    }
  }
}

// ---------------------------------------------------------------- one net

void Extractor::extractNet(int net, RcTree& t, double& coupling, Stats& st) const {
  const Net& N = db_.nets[net];
  const Tech& T = db_.tech;
  const double um = 1.0 / T.dbu;
  coupling = 0;
  const size_t np = N.pins.size();
  struct Node { int layer; Point p; double c = 0; };
  std::vector<Node> nodes;
  struct Edge { int to; double r; };
  std::vector<std::vector<Edge>> adj;
  std::map<std::pair<int, std::pair<int, int>>, int> id;
  auto node = [&](int layer, Point p) {
    auto r = id.emplace(std::make_pair(layer, std::make_pair(p.x, p.y)), (int)nodes.size());
    if (r.second) { nodes.push_back({layer, p, 0}); adj.emplace_back(); }
    return r.first->second;
  };
  auto link = [&](int a, int b, double r) { adj[a].push_back({b, r}); adj[b].push_back({a, r}); };

  // Points where a wire may have to be cut: other wire ends, vias and crossings.
  std::map<std::pair<int, int>, std::vector<int>> onRow, onCol;  // (layer, y) -> x, (layer, x) -> y
  auto point = [&](int layer, Point p) { onRow[{layer, p.y}].push_back(p.x); onCol[{layer, p.x}].push_back(p.y); };
  for (auto& w : N.wires) { point(w.layer, w.a); point(w.layer, w.b); }
  for (auto& v : N.vias) { const ViaDef& d = T.vias[v.via]; point(d.bot, v.p); point(d.top, v.p); }
  std::map<int, std::vector<const Wire*>> across[2];  // per layer, along x and along y
  for (auto& w : N.wires) if (!(w.a == w.b)) across[w.a.x == w.b.x][w.layer].push_back(&w);
  for (auto& l : across[1]) {
    auto h = across[0].find(l.first);
    if (h == across[0].end()) continue;
    for (const Wire* v : l.second) for (const Wire* w : h->second) {
      Point c(v->a.x, w->a.y);
      if (c.x > std::min(w->a.x, w->b.x) && c.x < std::max(w->a.x, w->b.x) && c.y >= std::min(v->a.y, v->b.y) && c.y <= std::max(v->a.y, v->b.y)) point(l.first, c);
      else if (c.x >= std::min(w->a.x, w->b.x) && c.x <= std::max(w->a.x, w->b.x) && c.y > std::min(v->a.y, v->b.y) && c.y < std::max(v->a.y, v->b.y)) point(l.first, c);
    }
  }
  // Wires that run over the metal of a pin are cut there, too.
  struct Contact { int pin, layer; Point p; };
  std::vector<Contact> contacts;
  std::vector<LShape> shapes;
  for (size_t i = 0; i < np; i++) {
    shapes.clear();
    db_.pinShapes(N.pins[i], shapes);
    for (auto& s : shapes)
      for (auto& w : N.wires) {
        if (w.layer != s.layer || w.a == w.b) continue;
        const int lx = std::min(w.a.x, w.b.x), hx = std::max(w.a.x, w.b.x), ly = std::min(w.a.y, w.b.y), hy = std::max(w.a.y, w.b.y);
        if (!Rect(lx, ly, hx, hy).bloat(w.width / 2).touches(s.r)) continue;
        Point c = s.r.center();
        c.x = std::min(std::max(c.x, lx), hx);
        c.y = std::min(std::max(c.y, ly), hy);
        point(w.layer, c);
        contacts.push_back({(int)i, w.layer, c});
      }
  }
  for (auto* m : {&onRow, &onCol}) for (auto& kv : *m) { std::sort(kv.second.begin(), kv.second.end()); kv.second.erase(std::unique(kv.second.begin(), kv.second.end()), kv.second.end()); }
  for (auto& w : N.wires) {
    if (w.a == w.b) { node(w.layer, w.a); continue; }
    bool hor = w.a.y == w.b.y;
    const auto& v = hor ? onRow[{w.layer, w.a.y}] : onCol[{w.layer, w.a.x}];
    int lo = hor ? std::min(w.a.x, w.b.x) : std::min(w.a.y, w.b.y), hi = hor ? std::max(w.a.x, w.b.x) : std::max(w.a.y, w.b.y);
    const Layer& L = T.layers[w.layer];
    double rum = Parasitics::layerR(L, T) * (w.width > 0 ? (double)L.width / w.width : 1);
    int prev = -1;
    bool prevEnd = true;
    Point pp;
    for (auto it = std::lower_bound(v.begin(), v.end(), lo); it != v.end() && *it <= hi; ++it) {
      Point p = hor ? Point(*it, w.a.y) : Point(w.a.x, *it);
      int n = node(w.layer, p);
      if (prev >= 0) {
        double g, c;
        wireCap(net, w.layer, pp, p, w.width, g, c);
        // Wires extend past their end points by half their width.
        double len = manhattan(pp, p), more = ((prevEnd ? 0.5 : 0) + (*it == hi ? 0.5 : 0)) * w.width;
        prevEnd = false;
        g *= 1 + more / len;
        c *= 1 + more / len;
        coupling += c;
        nodes[prev].c += (g + c) / 2;
        nodes[n].c += (g + c) / 2;
        link(prev, n, manhattan(pp, p) * um * rum);
      }
      prev = n;
      pp = p;
    }
  }
  for (auto& v : N.vias) {
    const ViaDef& d = T.vias[v.via];
    double r = Parasitics::viaR(T.layers[d.cut]) / std::max<size_t>(1, d.cutR.size());
    link(node(d.bot, v.p), node(d.top, v.p), r);
  }

  // Pins join all nodes that lie on their metal.
  const int wires = (int)nodes.size();
  std::vector<int> pinNode(np);
  std::map<int, std::vector<int>> byLayer;
  for (int i = 0; i < wires; i++) byLayer[nodes[i].layer].push_back(i);
  int root = -1;
  size_t ct = 0;
  for (size_t i = 0; i < np; i++) {
    int p = N.pins[i];
    pinNode[i] = (int)nodes.size();
    nodes.push_back({-1, db_.pinLoc(p), 0});
    adj.emplace_back();
    if (db_.isDriver(p) && root < 0) root = pinNode[i];
    bool any = false;
    for (; ct < contacts.size() && contacts[ct].pin == (int)i; ct++) {
      auto it = id.find({contacts[ct].layer, {contacts[ct].p.x, contacts[ct].p.y}});
      if (it != id.end()) { link(pinNode[i], it->second, 0); any = true; }
    }
    shapes.clear();
    db_.pinShapes(p, shapes);
    for (auto& s : shapes) {
      auto it = byLayer.find(s.layer);
      if (it == byLayer.end()) continue;
      const Rect box = s.r.bloat(T.layers[s.layer].width / 2);  // half a wire or via pad
      for (int n : it->second) if (box.contains(nodes[n].p)) { link(pinNode[i], n, 0); any = true; }
    }
    if (!any) {
      int best = -1;
      int64_t bd = INT64_MAX;
      for (int n = 0; n < wires; n++) { int64_t d = manhattan(nodes[n].p, nodes[pinNode[i]].p); if (d < bd) { bd = d; best = n; } }
      if (best >= 0) { link(pinNode[i], best, 0); st.stray++; }
    }
  }
  if (np == 0) return;
  if (root < 0) root = pinNode[0];

  // Tree of least resistance from the driver; loops are opened at their far end.
  const double inf = 1e30;
  std::vector<double> dist(nodes.size(), inf);
  std::vector<int> par(nodes.size(), -1), pos(nodes.size(), -1);
  std::vector<double> rp(nodes.size(), 0);
  using QE = std::pair<double, int>;
  std::priority_queue<QE, std::vector<QE>, std::greater<QE>> q;
  std::vector<char> done(nodes.size(), 0);
  std::vector<int> order;
  auto grow = [&] {
    while (!q.empty()) {
      auto [d, u] = q.top();
      q.pop();
      if (done[u]) continue;
      done[u] = 1;
      order.push_back(u);
      for (auto& e : adj[u]) if (!done[e.to] && d + e.r + 1e-9 < dist[e.to]) { dist[e.to] = d + e.r + 1e-9; par[e.to] = u; rp[e.to] = e.r; q.emplace(dist[e.to], e.to); }
    }
  };
  dist[root] = 0;
  q.emplace(0, root);
  grow();
  // Pieces that touch without a common point, or real opens: hook up the closest place.
  while (order.size() < nodes.size()) {
    int bu = -1, bv = -1;
    int64_t bd = INT64_MAX;
    for (size_t v = 0; v < nodes.size(); v++) if (!done[v])
      for (int u : order) {
        if (order.size() * nodes.size() > 4000000 && bu >= 0) break;
        int64_t d = manhattan(nodes[u].p, nodes[v].p) + (nodes[u].layer == nodes[v].layer ? 0 : T.dbu / 100);
        if (d < bd) { bd = d; bu = u; bv = (int)v; }
      }
    if (bu < 0) break;
    par[bv] = bu;
    rp[bv] = 0;
    dist[bv] = dist[bu];
    q.emplace(dist[bv], bv);
    st.open++;
    grow();
  }
  for (int u : order) pos[u] = t.addNode(par[u] < 0 ? -1 : pos[par[u]], rp[u], nodes[u].c);
  t.pinNode.resize(np);
  for (size_t i = 0; i < np; i++) t.pinNode[i] = pos[pinNode[i]];
}

int Extractor::run(bool verbose) {
  Timer tm;
  const Tech& T = db_.tech;
  shapes_ = LayerShapes();
  shapes_.s.resize(T.layers.size());
  collectRoutes(db_, shapes_);
  for (size_t n = 0; n < db_.nets.size(); n++) {
    if (db_.nets[n].dead) continue;
    for (auto& w : db_.nets[n].swires) shapes_.s[w.layer].push_back({w.r, (int)n, DShape::FIXED, -1});
  }
  shapes_.index(db_);
  trees_.assign(db_.nets.size(), RcTree());
  couple_.assign(db_.nets.size(), 0);
  pins_.assign(db_.nets.size(), {});
  std::vector<int> todo;
  for (size_t n = 0; n < db_.nets.size(); n++) {
    const Net& N = db_.nets[n];
    if (!N.dead && !isPG(N.use) && N.pins.size() > 1 && (!N.wires.empty() || !N.vias.empty())) todo.push_back((int)n);
  }
  for (int n : todo) pins_[n] = db_.nets[n].pins;
  std::vector<Stats> st(threadCount() + 1);
  parallelDynamic((int)todo.size(), [&](int i, int th) { extractNet(todo[i], trees_[todo[i]], couple_[todo[i]], st[th]); }, 16);
  int stray = 0, open = 0;
  for (auto& s : st) { stray += s.stray; open += s.open; }
  shapes_ = LayerShapes();
  double c = 0, k = 0;
  for (int n : todo) { c += trees_[n].wireCap(); k += couple_[n]; }
  if (verbose) info("RCX", 3, "extracted %zu nets, wire capacitance %.2f pF, %.0f%% of it between wires, %.1fs", todo.size(), c, c > 0 ? 100 * k / c : 0, tm.sec());
  if (stray) warn("RCX", 4, "%d pins do not touch their routes", stray);
  if (open) warn("RCX", 5, "%d open places were bridged", open);
  metric("rcx_wire_cap_pf", c);
  return (int)todo.size();
}

bool Extractor::tree(int net, RcTree& t) const {
  if (!valid(net)) return false;
  // The netlist may have changed since: new pins need a new tree, another order does not.
  const std::vector<int>&now = db_.nets[net].pins, &was = pins_[net];
  t = trees_[net];
  if (now == was) return true;
  if (now.size() != was.size()) return false;
  std::unordered_map<int, int> at;
  for (size_t i = 0; i < was.size(); i++) at[was[i]] = trees_[net].pinNode[i];
  for (size_t i = 0; i < now.size(); i++) {
    auto k = at.find(now[i]);
    if (k == at.end()) return false;
    t.pinNode[i] = k->second;
  }
  return true;
}

void Extractor::setTree(int net, RcTree t) {
  if ((int)trees_.size() <= net) { trees_.resize(db_.nets.size()); couple_.resize(db_.nets.size(), 0); pins_.resize(db_.nets.size()); }
  trees_[net] = std::move(t);
  pins_[net] = db_.nets[net].pins;
}

}  // namespace hue

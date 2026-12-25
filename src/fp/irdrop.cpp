// The grid becomes a resistor network: every shape is cut where vias, crossing shapes and cells
// touch it. Cells draw their average current from the rail under them. Conjugate gradients with a
// diagonal preconditioner solve for the voltage drop, which is zero at the supply points.
#include "fp/irdrop.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "drt/shapes.h"
#include "sta/parasitics.h"
#include "util/log.h"

namespace hue {

IrResult analyzeIr(const Db& db, const IrOptions& o) {
  const Net& N = db.nets[o.net];
  const Tech& T = db.tech;
  if (N.swires.empty()) fail("IR", 1, "net %s has no power grid", N.name.c_str());
  IrResult res;
  const double um = 1.0 / T.dbu;

  LayerShapes S;
  S.s.assign(T.layers.size(), {});
  std::vector<std::pair<int, int>> where;  // shape -> (layer, position in the layer)
  for (size_t i = 0; i < N.swires.size(); i++) {
    auto& v = S.s[N.swires[i].layer];
    where.emplace_back(N.swires[i].layer, (int)v.size());
    v.push_back({N.swires[i].r, o.net, DShape::FIXED, (int)i});
  }
  S.index(db);
  const auto along = [&](int i, Point p) { const Rect& r = N.swires[i].r; return r.w() >= r.h() ? std::min(std::max(p.x, r.lx), r.hx) : std::min(std::max(p.y, r.ly), r.hy); };

  // Points on each shape: (coordinate, tap). Taps with the same number are one electrical node.
  struct Mark { int c, tap; };
  std::vector<std::vector<Mark>> marks(N.swires.size());
  int taps = 0;
  struct Res { int a, b; double g; int layer; double width; Point p; };
  std::vector<Res> R;
  auto touch = [&](int layer, const Rect& r, Point p, int tap) {
    bool any = false;
    S.idx[layer].query(r, [&](int k) { int i = S.s[layer][k].obj; marks[i].push_back({along(i, p), tap}); any = true; });
    return any;
  };
  LayerShapes pads;  // stacked vias meet pad on pad, without a wire between them
  pads.s.assign(T.layers.size(), {});
  for (auto& v : N.svias) {
    const ViaDef& d = T.vias[v.via];
    int a = taps++, b = taps++;
    pads.s[d.bot].push_back({d.botBox.shift(v.p.x, v.p.y), o.net, DShape::VIA, a});
    pads.s[d.top].push_back({d.topBox.shift(v.p.x, v.p.y), o.net, DShape::VIA, b});
    touch(d.bot, d.botBox.shift(v.p.x, v.p.y), v.p, a);
    touch(d.top, d.topBox.shift(v.p.x, v.p.y), v.p, b);
    const double n = std::max<size_t>(1, d.cutR.size());
    R.push_back({a, b, n / std::max(1e-9, Parasitics::viaR(T.layers[d.cut])), d.cut, n, v.p});
  }
  std::vector<std::pair<int, int>> same;
  pads.index(db);
  for (size_t l = 0; l < pads.s.size(); l++)
    for (auto& q : pads.s[l]) pads.idx[l].query(q.r, [&](int k) { if (pads.s[l][k].obj > q.obj) same.emplace_back(q.obj, pads.s[l][k].obj); });
  // Shapes of one layer that touch each other.
  for (size_t l = 0; l < S.s.size(); l++)
    for (size_t k = 0; k < S.s[l].size(); k++)
      S.idx[l].query(S.s[l][k].r, [&](int q) {
        if (q <= (int)k) return;
        Point c = S.s[l][k].r.intersect(S.s[l][q].r).center();
        int t = taps++;
        for (int z : {(int)k, q}) marks[S.s[l][z].obj].push_back({along(S.s[l][z].obj, c), t});
      });
  // Cells.
  res.drop.assign(db.insts.size(), -1.f);
  std::vector<int> instTap(db.insts.size(), -1);
  std::vector<LShape> ps;
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat == PStat::NONE) continue;
    const Macro& m = db.mac(I);
    for (size_t t = 0; t < m.terms.size() && instTap[i] < 0; t++) {
      if (db.pins[I.pins[t]].net != o.net) continue;
      ps.clear();
      db.pinShapes(I.pins[t], ps);
      for (auto& q : ps) {
        if (!T.layers[q.layer].isRouting()) continue;
        bool hit = false;
        S.idx[q.layer].query(q.r, [&](int) { hit = true; });
        if (!hit) continue;
        instTap[i] = taps++;
        touch(q.layer, q.r, q.r.center(), instTap[i]);
        break;
      }
    }
  }
  // Supply points.
  std::vector<int> src;
  std::vector<double> srcDrop;
  int top = 0;
  for (auto& w : N.swires) top = std::max(top, T.layers[w.layer].level);
  if (o.sources.empty()) {
    for (size_t i = 0; i < N.swires.size(); i++) if (T.layers[N.swires[i].layer].level == top) {
      const Rect& r = N.swires[i].r;
      bool h = r.w() >= r.h();
      for (int c : {h ? r.lx : r.ly, h ? r.hx : r.hy}) { marks[i].push_back({c, taps}); src.push_back(taps++); srcDrop.push_back(0); }
    }
  } else for (auto& s : o.sources) {
    int best = -1;
    int64_t bd = INT64_MAX;
    for (size_t i = 0; i < N.swires.size(); i++) if (T.layers[N.swires[i].layer].level == top) {
      const Rect& r = N.swires[i].r;
      int64_t d = std::max({r.lx - s.p.x, s.p.x - r.hx, 0}) + (int64_t)std::max({r.ly - s.p.y, s.p.y - r.hy, 0});
      if (d < bd) { bd = d; best = (int)i; }
    }
    if (best < 0) continue;
    marks[best].push_back({along(best, s.p), taps});
    src.push_back(taps++);
    srcDrop.push_back(s.drop);
  }
  if (src.empty()) fail("IR", 2, "no supply point on net %s", N.name.c_str());

  // Marks at the same place of a shape are one node; neighbours are joined by wire resistance.
  std::vector<int> up(taps);
  std::iota(up.begin(), up.end(), 0);
  auto find = [&](int a) { while (up[a] != a) a = up[a] = up[up[a]]; return a; };
  for (auto& q : same) up[find(q.first)] = find(q.second);
  for (size_t i = 0; i < marks.size(); i++) {
    auto& v = marks[i];
    std::sort(v.begin(), v.end(), [](const Mark& a, const Mark& b) { return a.c < b.c; });
    const Layer& L = T.layers[N.swires[i].layer];
    const Rect& r = N.swires[i].r;
    const bool h = r.w() >= r.h();
    const double width = (h ? r.h() : r.w()) * um, rum = Parasitics::layerR(L, T) * (L.width * um) / width;
    for (size_t k = 1; k < v.size(); k++) {
      if (v[k].c == v[k - 1].c || rum <= 0) { up[find(v[k].tap)] = find(v[k - 1].tap); continue; }
      Point p = r.center();
      (h ? p.x : p.y) = (v[k].c + v[k - 1].c) / 2;
      R.push_back({v[k - 1].tap, v[k].tap, 1 / ((v[k].c - v[k - 1].c) * um * rum), N.swires[i].layer, width, p});
    }
  }
  std::vector<int> node(taps, -1);
  int n = 0;
  for (int i = 0; i < taps; i++) { int r = find(i); if (node[r] < 0) node[r] = n++; node[i] = node[r]; }
  std::vector<double> I(n, 0), fixed(n, -1);
  for (size_t i = 0; i < src.size(); i++) fixed[node[src[i]]] = srcDrop[i];
  for (size_t i = 0; i < db.insts.size(); i++) if (instTap[i] >= 0) { double c = i < o.power.size() ? o.power[i] / o.voltage : 0; I[node[instTap[i]]] += c; res.current += c; }

  // Compressed rows of the conductance matrix.
  std::vector<int> start(n + 1, 0);
  for (auto& r : R) { r.a = node[r.a]; r.b = node[r.b]; if (r.a != r.b) { start[r.a + 1]++; start[r.b + 1]++; } }
  std::partial_sum(start.begin(), start.end(), start.begin());
  std::vector<int> col(start[n]), at(start.begin(), start.end() - 1);
  std::vector<double> val(start[n]), diag(n, 0);
  for (auto& r : R) if (r.a != r.b) { col[at[r.a]] = r.b; val[at[r.a]++] = r.g; col[at[r.b]] = r.a; val[at[r.b]++] = r.g; diag[r.a] += r.g; diag[r.b] += r.g; }
  // Nodes without a path to a supply cannot be solved.
  std::vector<char> alive(n, 0);
  std::vector<int> stack;
  for (int i = 0; i < n; i++) if (fixed[i] >= 0) { alive[i] = 1; stack.push_back(i); }
  while (!stack.empty()) { int u = stack.back(); stack.pop_back(); for (int k = start[u]; k < start[u + 1]; k++) if (!alive[col[k]]) { alive[col[k]] = 1; stack.push_back(col[k]); } }

  std::vector<double> x(n, 0), r(n, 0), z(n, 0), p(n, 0), Ap(n, 0);
  auto isFree = [&](int i) { return alive[i] && fixed[i] < 0; };
  for (int i = 0; i < n; i++) if (fixed[i] >= 0) x[i] = fixed[i];
  double bb = 0, rz = 0;
  for (int i = 0; i < n; i++) if (isFree(i)) {
    double b = I[i];
    for (int k = start[i]; k < start[i + 1]; k++) if (fixed[col[k]] >= 0) b += val[k] * fixed[col[k]];
    r[i] = b;
    bb += b * b;
    z[i] = r[i] / diag[i];
    p[i] = z[i];
    rz += r[i] * z[i];
  }
  double rr = bb;
  for (; res.iterations < 20000 && rr > 1e-18 * bb && bb > 0; res.iterations++) {
    double pAp = 0;
    for (int i = 0; i < n; i++) if (isFree(i)) {
      double s = diag[i] * p[i];
      for (int k = start[i]; k < start[i + 1]; k++) s -= val[k] * p[col[k]];
      Ap[i] = s;
      pAp += s * p[i];
    }
    double a = rz / pAp, rz2 = 0;
    rr = 0;
    for (int i = 0; i < n; i++) if (isFree(i)) { x[i] += a * p[i]; r[i] -= a * Ap[i]; rr += r[i] * r[i]; z[i] = r[i] / diag[i]; rz2 += r[i] * z[i]; }
    double be = rz2 / rz;
    rz = rz2;
    for (int i = 0; i < n; i++) if (isFree(i)) p[i] = z[i] + be * p[i];
  }
  res.residual = bb > 0 ? std::sqrt(rr / bb) : 0;
  res.nodes = n;
  res.resistors = (int)R.size();
  res.sources = (int)src.size();
  int cells = 0;
  for (size_t i = 0; i < db.insts.size(); i++) {
    if (instTap[i] < 0) continue;
    int k = node[instTap[i]];
    if (!alive[k]) { res.floating++; continue; }
    double d = x[k];
    res.drop[i] = (float)d;
    res.average += d;
    cells++;
    if (res.worstInst < 0 || d > res.worst) { res.worst = d; res.worstInst = (int)i; }
  }
  if (cells) res.average /= cells;

  // Current density.
  std::vector<IrLayer> L(T.layers.size());
  for (auto& q : R) {
    if (q.a == q.b || !alive[q.a]) continue;
    double c = std::fabs(x[q.a] - x[q.b]) * q.g, j = c / q.width;
    IrLayer& y = L[q.layer];
    y.layer = q.layer;
    y.limit = T.layers[q.layer].dcDensity;
    if (y.limit > 0 && j > y.limit) y.over++;
    if (j > y.maxDensity) { y.maxDensity = j; y.maxCurrent = c; y.where = q.p; }
  }
  for (auto& y : L) if (y.layer >= 0) res.layers.push_back(y);
  std::sort(res.layers.begin(), res.layers.end(), [](const IrLayer& a, const IrLayer& b) { return a.layer < b.layer; });
  return res;
}

}  // namespace hue

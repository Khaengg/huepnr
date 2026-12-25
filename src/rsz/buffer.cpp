// Buffer insertion on Steiner trees by dynamic programming (van Ginneken with wire and slew limits).
#include <algorithm>
#include <cmath>

#include "grt/steiner.h"
#include "rsz/rsz.h"
#include "util/log.h"

namespace hue {

void Resizer::Buf::eval(double c, double& d, double& s) const {
  size_t n = load.size();
  if (c <= load[0]) { d = delay[0]; s = slew[0]; return; }
  size_t i = std::upper_bound(load.begin(), load.end(), c) - load.begin();
  if (i >= n) i = n - 1;
  double t = (c - load[i - 1]) / (load[i] - load[i - 1]);
  d = delay[i - 1] + t * (delay[i] - delay[i - 1]);
  s = slew[i - 1] + t * (slew[i] - slew[i - 1]);
}

namespace {
const double kWire = 0.9;       // share of the Elmore delay seen at the 50% crossing
const double kSlew = 2.2;       // 10-90 transition of one pole, per time constant
const size_t kKeep = 20;        // options kept per place
}  // namespace

Resizer::Plan Resizer::plan(int net, Mode mode, const RszOptions& o, bool trySizes, double areaWorth) {
  Plan P;
  const Net& N = db_.nets[net];
  int d = db_.netDriver(net);
  if (d < 0 || N.pins.size() < 2 || !db_.pinPlaced(d) || bufs_.empty()) return P;
  const int di = db_.pins[d].inst;
  int dp = -1;
  double portSlew = 0;
  const LibCell* dc = di >= 0 ? sta_.cell(di) : sta_.drivingCell(d, dp, portSlew);
  if (di >= 0) dp = sta_.portOfPin(d);
  if (di >= 0 && (!dc || dp < 0)) return P;

  // Tree over the pins with extra places on long pieces.
  std::vector<Point> pts = {db_.pinLoc(d)};
  std::vector<int> pin = {d};
  for (int p : N.pins) if (p != d) { if (!db_.pinPlaced(p) || db_.isDriver(p)) return P; pts.push_back(db_.pinLoc(p)); pin.push_back(p); }
  SteinerTree T = steinerTree(pts, mode == TIMING ? 0.3 : 0.0);
  std::vector<int> order = T.topoOrder();
  std::vector<int> par, idx(T.pts.size(), -1);
  double um = 1.0 / db_.tech.dbu;
  for (int v : order) {
    int u = T.parent[v] < 0 ? -1 : idx[T.parent[v]];
    if (u >= 0) {
      Point a = T.pts[T.parent[v]], b = T.pts[v];
      int64_t len = manhattan(a, b);
      double step = step_;
      if (o.maxWire > 0 && (step <= 0 || step > o.maxWire * db_.tech.dbu / 3)) step = o.maxWire * db_.tech.dbu / 3;
      int k = step > 0 ? (int)std::min<int64_t>(40, (int64_t)(len / step)) : 0;
      // Walk along x first, then y.
      for (int i = 1; i <= k; i++) {
        int64_t t = len * i / (k + 1);
        int64_t dx = std::llabs((int64_t)b.x - a.x);
        Point q = t <= dx ? Point(a.x + (int)(b.x > a.x ? t : -t), a.y) : Point(b.x, a.y + (int)(b.y > a.y ? t - dx : dx - t));
        P.at.push_back(q);
        P.pin.push_back(-1);
        par.push_back(u);
        u = (int)P.at.size() - 1;
      }
    }
    idx[v] = (int)P.at.size();
    P.at.push_back(T.pts[v]);
    P.pin.push_back(v < T.npins && v > 0 ? pin[v] : -1);
    par.push_back(u);
  }
  size_t n = P.at.size();
  std::vector<std::vector<int>> child(n);
  for (size_t v = 1; v < n; v++) child[par[v]].push_back((int)v);

  WireRc w = sta_.par.wireOf(net);
  const double load0 = sta_.netCap(net);
  if (sta_.par.mode != Parasitics::PLACEMENT) {
    // The net has routes or an extraction: scale the wire model to its present load.
    double have = load0, est = T.length() * um * w.c;
    for (size_t i = 1; i < pin.size(); i++) have -= std::max(sta_.pinCap(pin[i], 0), sta_.pinCap(pin[i], 1));
    if (est > 0 && have > 0) w.c *= std::max(0.7, std::min(3.0, have / est));
  }
  const double span = sta_.slewSpan();
  const double slewScale = kSlew / span * 1.0;  // wire transition in library units per Elmore delay
  double slewMax = kUnset;
  for (size_t i = 1; i < pin.size(); i++) slewMax = std::min(slewMax, sta_.slewLimit(pin[i]));
  const double sm = 1 - o.slewMargin / 100 - 0.05, cm = 1 - o.capMargin / 100 - 0.02;
  if (slewMax < kUnset / 2) slewMax *= sm;
  double fanMax = sta_.fanoutLimit(d);
  const double maxWire = o.maxWire;

  // Delay of the driver today, which the slacks of the sinks refer to.
  double inSlew = slewTyp_, now = 0;
  if (dc) {
    double s = portSlew;
    if (di >= 0) for (int ai : dc->arcsTo[dp]) { int f = sta_.pinOfPort(di, dc->arcs[ai].from); if (f >= 0 && !isCheckArc(dc->arcs[ai].type)) s = std::max(s, (double)sta_.pinSlew(f)); }
    inSlew = std::min(s, slewMax < kUnset / 2 ? slewMax : 10 * slewTyp_);
    now = sta_.cellDelay(*dc, dp, inSlew, load0);
  }

  // eff is what options are ranked by: slack in timing mode, negated cost in DRV mode.
  const double lam = mode != TIMING ? 0 : areaWorth >= 0 ? areaWorth : 0.01 * slewTyp_ / std::max(1e-9, bufs_[0].area);
  const double eps = mode == TIMING ? 1 : 0.05 * bufs_[0].area / std::max(1e-9, slewTyp_);
  auto effOf = [&](double req, double area) { return mode == TIMING ? req - lam * area : eps * req - area; };
  std::vector<std::vector<int>> L(n);
  std::vector<double> wlen(n, 0);
  auto& O = P.opt;
  O.reserve(n * 24);
  auto prune = [&](std::vector<int>& v) {
    std::sort(v.begin(), v.end(), [&](int a, int b) { return O[a].cap != O[b].cap ? O[a].cap < O[b].cap : O[a].eff > O[b].eff; });
    std::vector<int> k;
    for (int x : v) {
      bool dom = false;
      for (int y : k) if (O[y].eff >= O[x].eff && O[y].wire <= O[x].wire && O[y].fan <= O[x].fan && (maxWire <= 0 || O[y].len <= O[x].len)) { dom = true; break; }
      if (!dom) k.push_back(x);
    }
    if (k.size() > kKeep) {
      // Keep the lightest, the best and an even spread between them.
      std::vector<int> t;
      size_t best = 0;
      for (size_t i = 0; i < k.size(); i++) if (O[k[i]].eff > O[k[best]].eff) best = i;
      for (size_t i = 0; i < kKeep; i++) t.push_back(k[i * (k.size() - 1) / (kKeep - 1)]);
      t.push_back(k[best]);
      std::sort(t.begin(), t.end());
      t.erase(std::unique(t.begin(), t.end()), t.end());
      std::sort(t.begin(), t.end(), [&](int a, int b) { return O[a].cap < O[b].cap; });
      k = t;
    }
    v = k;
  };
  const double capHard = bufs_.back().maxCap > 0 ? std::max(bufs_.back().maxCap, dc ? sta_.capLimit(d) < kUnset / 2 ? sta_.capLimit(d) : 0.0 : 0.0) : kUnset;

  for (size_t vi = n; vi-- > 0;) {
    // Nodes were created parents first, so children have higher numbers.
    int v = (int)vi;
    std::vector<int> cur;
    if (P.pin[v] >= 0) {
      int p = P.pin[v];
      double wd = 0;
      for (int rf = 0; rf < 2; rf++) wd = std::max(wd, (double)sta_.corners[0].wireDelay[p][MAX][rf]);
      double q = 0;
      if (mode == TIMING) { q = sta_.pinSlack(p, MAX); q = std::min(q, 1e3) + now + wd; }
      Opt x{};
      x.cap = (float)std::max(sta_.pinCap(p, 0), sta_.pinCap(p, 1));
      x.req = (float)q;
      x.area = 0; x.wire = 0; x.len = 0; x.fan = 1; x.buf = -1; x.node = v; x.a = x.b = -1;
      x.eff = (float)effOf(x.req, 0);
      O.push_back(x);
      cur.push_back((int)O.size() - 1);
    }
    for (int c : child[v]) {
      // Lift the options of the child over the wire.
      double len = manhattan(P.at[v], P.at[c]) * um, r = len * w.r, cw = len * w.c;
      std::vector<int> up;
      for (int i : L[c]) {
        Opt x = O[i];
        double el = r * (cw / 2 + x.cap);
        x.cap += (float)cw;
        x.req -= (float)(kWire * el);
        x.wire += (float)el;
        x.len += (float)len;
        x.eff = (float)effOf(x.req, x.area);
        if (x.cap > 1.05 * capHard && L[c].size() > 1 && i != L[c][0]) continue;
        x.buf = -1; x.node = v; x.a = i; x.b = -1;
        O.push_back(x);
        up.push_back((int)O.size() - 1);
      }
      if (cur.empty()) { cur = up; prune(cur); continue; }
      std::vector<int> m;
      for (int i : cur) for (int j : up) {
        const Opt &a = O[i], &b = O[j];
        Opt x{};
        x.cap = a.cap + b.cap;
        x.req = std::min(a.req, b.req);
        x.area = a.area + b.area;
        x.wire = std::max(a.wire, b.wire);
        x.len = a.len + b.len;
        x.fan = a.fan + b.fan;
        x.eff = (float)effOf(x.req, x.area);
        x.buf = -1; x.node = v; x.a = i; x.b = j;
        O.push_back(x);
        m.push_back((int)O.size() - 1);
      }
      prune(m);
      cur = m;
    }
    // A buffer here.
    if (!cur.empty()) {
      size_t m = cur.size();
      for (size_t k = 0; k < bufs_.size(); k++) {
        const Buf& B = bufs_[k];
        int best = -1;
        double be = -1e30, bq = 0;
        for (size_t i = 0; i < m; i++) {
          const Opt& x = O[cur[i]];
          if (x.buf >= 0 && x.node == v) continue;  // two in a row at one place
          if (B.maxCap > 0 && x.cap > B.maxCap * cm) continue;
          if (x.fan > fanMax || (maxWire > 0 && x.len > maxWire)) continue;
          double dl, sl;
          B.eval(x.cap, dl, sl);
          double far = slewScale * x.wire;
          if (slewMax < kUnset / 2 && std::sqrt(sl * sl + far * far) > slewMax) continue;
          double q = x.req - dl, e = effOf(q, x.area + B.area);
          if (e > be) { be = e; best = cur[i]; bq = q; }
        }
        if (best < 0) continue;
        Opt x{};
        x.cap = (float)B.cin; x.req = (float)bq; x.area = O[best].area + (float)B.area; x.wire = 0; x.len = 0; x.fan = 1;
        x.eff = (float)be; x.buf = (int)k; x.node = v; x.a = best; x.b = -1;
        O.push_back(x);
        cur.push_back((int)O.size() - 1);
      }
      prune(cur);
    }
    L[v] = std::move(cur);
  }

  // The driver picks an option.
  std::vector<int> macros;
  if (di >= 0) {
    macros.push_back(db_.insts[di].macro);
    if (trySizes && !db_.insts[di].dontTouch) for (int m : sizes(db_.insts[di].macro)) if (m != macros[0]) macros.push_back(m);
  } else macros.push_back(-1);
  double be = -1e30, bestViol = 1e30;
  for (int m : macros) {
    const LibCell* lc = m >= 0 ? sta_.cellOfMacro(m) : dc;
    int op = m >= 0 ? lc->findPort(dc->ports[dp].name) : dp;
    double lim = lc ? (lc->ports[op].maxCap > 0 ? lc->ports[op].maxCap * cm : kUnset) : kUnset;
    double extra = m >= 0 && m != macros[0] ? area(m) - area(macros[0]) : 0;
    for (int i : L[0]) {
      const Opt& x = O[i];
      double dl = 0, sl = 0;
      if (lc) dl = sta_.cellDelay(*lc, op, inSlew, x.cap, &sl);
      double far = slewScale * x.wire, sk = std::sqrt(sl * sl + far * far);
      double viol = std::max(0.0, x.cap / lim - 1) + (slewMax < kUnset / 2 ? std::max(0.0, sk / slewMax - 1) : 0) + std::max(0.0, x.fan / fanMax - 1) + (maxWire > 0 ? std::max(0.0, x.len / maxWire - 1) : 0);
      double q = x.req - dl;
      double e = effOf(q, x.area + extra);
      if (viol < bestViol - 1e-6 || (viol <= bestViol + 1e-6 && e > be)) {
        bestViol = std::min(viol, bestViol);
        be = e;
        P.root = i;
        P.slack = q;
        P.area = x.area + extra;
        P.driver = m;
      }
    }
  }
  P.ok = P.root >= 0;
  return P;
}

int Resizer::apply(int net, const Plan& P, const char* prefix) {
  int d = db_.netDriver(net), di = db_.pins[d].inst;
  if (di >= 0 && P.driver >= 0 && P.driver != db_.insts[di].macro) swap(di, P.driver);
  int made = 0;
  // Collect the sinks below an option up to the next buffer, then recurse into the buffers.
  struct Todo { int opt; int net; };
  std::vector<Todo> q = {{P.root, net}};
  while (!q.empty()) {
    Todo t = q.back();
    q.pop_back();
    std::vector<int> st = {t.opt};
    while (!st.empty()) {
      const Opt& x = P.opt[st.back()];
      st.pop_back();
      if (x.buf >= 0) {
        // Everything below moves behind the new buffer.
        std::vector<int> loads, s2 = {x.a};
        while (!s2.empty()) {
          const Opt& y = P.opt[s2.back()];
          s2.pop_back();
          if (y.a < 0 && y.b < 0 && P.pin[y.node] >= 0) loads.push_back(P.pin[y.node]);
          if (y.a >= 0) s2.push_back(y.a);
          if (y.b >= 0) s2.push_back(y.b);
        }
        int b = insertBuffer(t.net, loads, bufs_[x.buf].macro, P.at[x.node], prefix);
        made++;
        q.push_back({x.a, db_.pins[sta_.pinOfPort(b, bufs_[x.buf].lc->bufOut)].net});
        continue;
      }
      if (x.a >= 0) st.push_back(x.a);
      if (x.b >= 0) st.push_back(x.b);
    }
  }
  return made;
}

}  // namespace hue

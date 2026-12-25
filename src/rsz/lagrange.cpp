// Gate sizing by Lagrangian relaxation.
//
// The problem "least area so that no path is late" is turned into "least area plus the delay of
// every arc times its price". Prices of the endpoints rise while they are late and fall when they
// have slack. Going backwards, the price of a pin is split over its fanin by criticality, which
// keeps the flow of prices balanced. With the prices fixed, each cell can pick its best size alone:
// its own area, its own delay, and what its input load costs the drivers.
#include <algorithm>
#include <cmath>

#include "rsz/rsz.h"
#include "util/log.h"
#include "util/parallel.h"

namespace hue {

const std::vector<int>& Resizer::arcMatch(const LibCell* a, const LibCell* b) {
  auto it = arcMatch_.find({a, b});
  if (it != arcMatch_.end()) return it->second;
  std::vector<int> m(a->arcs.size(), -1);
  std::vector<char> used(b->arcs.size(), 0);
  for (size_t i = 0; i < a->arcs.size(); i++) {
    const LibArc& x = a->arcs[i];
    for (size_t j = 0; j < b->arcs.size(); j++) {
      const LibArc& y = b->arcs[j];
      if (used[j] || x.type != y.type || x.sense != y.sense || a->ports[x.from].name != b->ports[y.from].name || a->ports[x.to].name != b->ports[y.to].name) continue;
      used[j] = 1;
      m[i] = (int)j;
      break;
    }
  }
  return arcMatch_[{a, b}] = m;
}

const std::vector<int>& Resizer::portMatch(const LibCell* a, const LibCell* b) {
  auto it = portMatch_.find({a, b});
  if (it != portMatch_.end()) return it->second;
  std::vector<int> m(a->ports.size(), -1);
  for (size_t i = 0; i < a->ports.size(); i++) m[i] = b->findPort(a->ports[i].name);
  return portMatch_[{a, b}] = m;
}

void Resizer::startPrices() {
  sta_.updateRequired();
  period_ = kUnset;
  for (auto& c : sta_.sdc.clocks) if (!c.dead && c.period > 0) period_ = std::min(period_, c.period);
  if (period_ > kUnset / 2) {
    period_ = 1e-3;
    for (int e : sta_.endpoints()) { double a = sta_.pinArrival(e, MAX); if (a < kUnset / 2) period_ = std::max(period_, a); }
  }
  area0_ = usedArea_;
  const auto& E = sta_.endpoints();
  nu_.assign(E.size(), 1.0 / std::max<size_t>(1, E.size()));
  violRef_ = std::max(1.0, std::max(0.02 * (double)E.size(), (double)sta_.violations(MAX)));
  price_ = 1;
}

void Resizer::updatePrices(const RszOptions& o) {
  const auto& E = sta_.endpoints();
  double w = sta_.worstSlack(MAX) - o.setupMargin;
  // The worst endpoints gain weight, the others fade.
  double sum = 0, floor = 1e-3 / std::max<size_t>(1, E.size());
  for (size_t i = 0; i < E.size(); i++) {
    double s = sta_.endSlack(E[i], MAX);
    if (s > kUnset / 2) { nu_[i] = 0; continue; }
    double x = (s - o.setupMargin - w) / (0.04 * period_);
    nu_[i] = std::max(floor, nu_[i] * std::exp(0.25 - std::min(2.0, x)));
    sum += nu_[i];
  }
  if (sum > 0) for (double& x : nu_) x /= sum;
  if (w < -1e-3 * period_) price_ = std::min(8.0, price_ * 1.12);
  else if (w > 0) price_ = std::max(0.05, price_ * 0.85);
}

// How critical each input edge is compared with the worst one of its cell, smoothed over the
// iterations so that sizes do not swing between two paths.
void Resizer::computeShare(double keep) {
  size_t N = db_.pins.size(), old = share_.size();
  share_.resize(N, {-1.f, -1.f});
  (void)old;
  const double tau = 0.012 * period_;
  parallelChunks((int)db_.insts.size(), [&](int b, int e, int) {
    for (int i = b; i < e; i++) {
      const LibCell* lc = db_.insts[i].dead ? nullptr : sta_.cell(i);
      if (!lc) continue;
      double m = kUnset;
      for (size_t p = 0; p < lc->ports.size(); p++) {
        int q = lc->ports[p].dir == PinDir::INPUT ? sta_.pinOfPort(i, (int)p) : -1;
        if (q >= 0 && db_.pins[q].net >= 0) m = std::min(m, (double)std::min(sta_.edgeSlack(q, 0), sta_.edgeSlack(q, 1)));
      }
      for (size_t p = 0; p < lc->ports.size(); p++) {
        int q = lc->ports[p].dir == PinDir::INPUT ? sta_.pinOfPort(i, (int)p) : -1;
        if (q < 0 || db_.pins[q].net < 0) continue;
        for (int rf = 0; rf < 2; rf++) {
          double s = sta_.edgeSlack(q, rf);
          double w = s > kUnset / 2 ? 0 : std::exp(-std::min(40.0, (s - m) / tau));
          share_[q][rf] = share_[q][rf] < 0 ? (float)w : (float)(keep * share_[q][rf] + (1 - keep) * w);
        }
      }
    }
  });
}

void Resizer::computeFlow(const RszOptions& o) {
  size_t N = db_.pins.size();
  flow_.assign(N, {0.f, 0.f});
  const double unit = area0_ / period_, tau = 0.012 * period_;
  const auto& E = sta_.endpoints();
  for (size_t i = 0; i < E.size(); i++) {
    double s = sta_.endSlack(E[i], MAX);
    if (s > kUnset / 2) continue;
    s -= o.setupMargin;
    double late = 1 / (1 + std::exp(std::max(-30.0, std::min(30.0, s / (0.01 * period_)))));
    double mu = unit * price_ * (late / violRef_ + nu_[i]);
    // The edge that is later pays.
    double a = sta_.edgeSlack(E[i], RISE), b = sta_.edgeSlack(E[i], FALL);
    double wa = a > kUnset / 2 ? 0 : 1, wb = b > kUnset / 2 ? 0 : 1;
    if (wa > 0 && wb > 0) { double m = std::min(a, b); wa = std::exp(-(a - m) / tau); wb = std::exp(-(b - m) / tau); }
    if (wa + wb <= 0) continue;
    flow_[E[i]][RISE] += (float)(mu * wa / (wa + wb));
    flow_[E[i]][FALL] += (float)(mu * wb / (wa + wb));
  }
  const auto& ord = sta_.levelOrder();
  struct In { int pin, rf; double w; };
  std::vector<In> in;
  for (size_t k = ord.size(); k-- > 0;) {
    int u = ord[k];
    auto f = flow_[u];
    if (f[0] <= 0 && f[1] <= 0) continue;
    const Pin& P = db_.pins[u];
    if (!db_.isDriver(u)) {
      int d = P.net >= 0 ? db_.netDriver(P.net) : -1;
      if (d >= 0) { flow_[d][0] += f[0]; flow_[d][1] += f[1]; }
      continue;
    }
    if (P.inst < 0) continue;
    const LibCell* lc = sta_.cell(P.inst);
    int op = lc ? sta_.portOfPin(u) : -1;
    if (op < 0) continue;
    for (int ro = 0; ro < 2; ro++) {
      if (f[ro] <= 0) continue;
      in.clear();
      for (int ai : lc->arcsTo[op]) {
        const LibArc& a = lc->arcs[ai];
        if (isCheckArc(a.type) || a.delay[ro].empty() || a.type == ArcType::PRESET || a.type == ArcType::CLEAR || !sta_.arcEnabled(P.inst, *lc, a)) continue;
        int q = sta_.pinOfPort(P.inst, a.from);
        if (q < 0 || db_.pins[q].net < 0) continue;
        for (int ri = 0; ri < 2; ri++) {
          bool oe[2];
          Sta::outEdges(a, ri, oe);
          if (!oe[ro]) continue;
          bool dup = false;
          for (auto& x : in) dup |= x.pin == q && x.rf == ri;
          if (dup) continue;
          if (share_[q][ri] > 0) in.push_back({q, ri, share_[q][ri]});
        }
      }
      double sum = 0;
      for (auto& x : in) sum += x.w;
      if (sum > 0) for (auto& x : in) flow_[x.pin][x.rf] += (float)(f[ro] * x.w / sum);
    }
  }
}

// One pass over all cells from the ends of the paths to their starts.
int Resizer::sizeSweep(const RszOptions& o) {
  const Corner& C = sta_.corners[0];
  size_t NN = db_.nets.size();
  std::vector<std::array<double, 2>> load(NN, {0, 0});
  for (size_t n = 0; n < NN; n++) if (!db_.nets[n].dead) { sta_.netCap((int)n); load[n] = {C.net[n].c[0], C.net[n].c[1]}; }
  // What one pF costs at each driver.
  std::vector<std::array<float, 2>> capPrice(db_.pins.size(), {0.f, 0.f});
  struct Lam { int arc; int ri, ro; float v; };
  std::vector<int> lev(db_.insts.size(), -1);
  int maxL = 0;
  for (size_t i = 0; i < db_.insts.size(); i++) {
    const Inst& I = db_.insts[i];
    const LibCell* lc = I.dead ? nullptr : sta_.cell((int)i);
    if (!lc || I.dontTouch || I.stat == PStat::FIXED || lc->isICG || lc->isMacro) continue;
    int l = -1;
    bool clk = false;
    for (size_t p = 0; p < lc->ports.size(); p++) {
      if (lc->ports[p].dir != PinDir::OUTPUT) continue;
      int x = sta_.pinOfPort((int)i, (int)p);
      if (x < 0 || db_.pins[x].net < 0) continue;
      l = std::max(l, sta_.level(x));
      clk |= sta_.isClockPin(x);
    }
    if (l < 0 || clk) continue;
    lev[i] = l;
    maxL = std::max(maxL, l);
  }
  // Prices of the arcs of a cell: the flow of the output edge split the same way as in computeFlow.
  auto arcPrices = [&](int i, const LibCell& lc, std::vector<Lam>& L) {
    L.clear();
    for (size_t op = 0; op < lc.ports.size(); op++) {
      if (lc.ports[op].dir != PinDir::OUTPUT) continue;
      int u = sta_.pinOfPort(i, (int)op);
      if (u < 0) continue;
      for (int ro = 0; ro < 2; ro++) {
        double f = flow_[u][ro];
        if (f <= 0) continue;
        size_t b = L.size();
        double sum = 0;
        for (int ai : lc.arcsTo[op]) {
          const LibArc& a = lc.arcs[ai];
          if (isCheckArc(a.type) || a.delay[ro].empty() || a.type == ArcType::PRESET || a.type == ArcType::CLEAR || !sta_.arcEnabled(i, lc, a)) continue;
          int q = sta_.pinOfPort(i, a.from);
          if (q < 0 || db_.pins[q].net < 0) continue;
          for (int ri = 0; ri < 2; ri++) {
            bool oe[2];
            Sta::outEdges(a, ri, oe);
            if (!oe[ro]) continue;
            if (share_[q][ri] > 0) L.push_back({ai, ri, ro, share_[q][ri]});
          }
        }
        for (size_t k = b; k < L.size(); k++) sum += L[k].v;
        for (size_t k = b; k < L.size(); k++) L[k].v = (float)(f * L[k].v / sum);
      }
    }
  };
  std::vector<std::vector<int>> byLev(maxL + 1);
  for (size_t i = 0; i < lev.size(); i++) if (lev[i] >= 0) byLev[lev[i]].push_back((int)i);
  parallelDynamic((int)db_.insts.size(), [&](int i, int) {
    const LibCell* lc = db_.insts[i].dead ? nullptr : sta_.cell(i);
    if (!lc) return;
    std::vector<Lam> L;
    arcPrices(i, *lc, L);
    for (auto& l : L) {
      const LibArc& a = lc->arcs[l.arc];
      int q = sta_.pinOfPort(i, a.from), u = sta_.pinOfPort(i, a.to), n = db_.pins[u].net;
      if (n < 0) continue;
      double c = load[n][l.ro], dc = std::max(0.05 * c, 1e-4), s = C.slew[q][MAX][l.ri];
      double g = a.delay[l.ro].eval(s, c + dc) - a.delay[l.ro].eval(s, c);
      if (!a.slew[l.ro].empty()) g += slewGain_ * (a.slew[l.ro].eval(s, c + dc) - a.slew[l.ro].eval(s, c));
      if (g > 0) capPrice[u][l.ro] += (float)(l.v * g / dc);
    }
  }, 64);
  // Fill the caches before going parallel.
  for (auto& v : byLev) for (int i : v) {
    int m0 = db_.insts[i].macro;
    const LibCell* a = sta_.cellOfMacro(m0);
    for (int m : sizes(m0)) if (m != m0) { arcMatch(a, sta_.cellOfMacro(m)); portMatch(a, sta_.cellOfMacro(m)); }
  }
  double worth = 1;  // price of area rises when the core is nearly full
  {
    double core = db_.toUm2(db_.coreArea()), lim = (o.maxUtil > 0 ? o.maxUtil / 100 : 0.9) * core;
    if (core > 0 && usedArea_ > 0.93 * lim) worth = 1 + 40 * std::max(0.0, usedArea_ / lim - 0.93);
  }
  static const double hyst = getenv("HYST") ? atof(getenv("HYST")) : 0.01;
  int changed = 0;
  std::vector<int> pick(db_.insts.size(), -1);
  for (int l = maxL; l >= 0; l--) {
    auto& V = byLev[l];
    if (V.empty()) continue;
    parallelChunks((int)V.size(), [&](int b, int e, int) {
      std::vector<Lam> L;
      for (int vi = b; vi < e; vi++) {
        int i = V[vi], m0 = db_.insts[i].macro;
        const std::vector<int>& sz = sizes(m0);
        if (sz.size() < 2) continue;
        const LibCell* c0 = sta_.cellOfMacro(m0);
        arcPrices(i, *c0, L);
        double best = 0, cost0 = 0;
        int bm = m0;
        bool bad0 = false;
        auto eval = [&](int m, bool& bad) {
          const LibCell* c = sta_.cellOfMacro(m);
          const std::vector<int>* am = c == c0 ? nullptr : &arcMatch_.at({c0, c});
          const std::vector<int>* pm = c == c0 ? nullptr : &portMatch_.at({c0, c});
          double J = worth * area(m);
          bad = false;
          for (size_t p = 0; p < c0->ports.size(); p++) {
            const LibPort& A = c0->ports[p];
            if (A.isPG) continue;
            int x = sta_.pinOfPort(i, (int)p), n = x >= 0 ? db_.pins[x].net : -1;
            if (n < 0) continue;
            int q = pm ? (*pm)[p] : (int)p;
            if (q < 0) { bad = true; return 1e30; }
            const LibPort& B = c->ports[q];
            if (A.dir == PinDir::OUTPUT) {
              double ld = std::max(load[n][0], load[n][1]);
              if (B.maxCap > 0 && ld > B.maxCap) { bad = true; J += 1e3 * area(m0) * (ld / B.maxCap - 1 + 0.01); }
            } else if (A.dir == PinDir::INPUT) {
              int d = db_.netDriver(n);
              if (d < 0) continue;
              double more = 0;
              for (int rf = 0; rf < 2; rf++) { J += capPrice[d][rf] * B.cap[rf]; more = std::max(more, B.cap[rf] - A.cap[rf]); }
              if (more > 0 && std::max(load[n][0], load[n][1]) + more > sta_.capLimit(d)) { bad = true; J += 1e3 * area(m0); }
            }
          }
          double lim = kUnset;
          for (auto& l : L) {
            int ai = am ? (*am)[l.arc] : l.arc;
            if (ai < 0) { bad = true; return 1e30; }
            const LibArc &a = c->arcs[ai];
            int q = sta_.pinOfPort(i, c0->arcs[l.arc].from), u = sta_.pinOfPort(i, c0->arcs[l.arc].to), n = db_.pins[u].net;
            double ld = n >= 0 ? load[n][l.ro] : 0, s = C.slew[q][MAX][l.ri];
            double so = a.slew[l.ro].empty() ? 0 : a.slew[l.ro].eval(s, ld);
            J += l.v * (a.delay[l.ro].eval(s, ld) + slewGain_ * so);
            (void)lim;
          }
          return J;
        };
        // Slew limits are checked on the worst arc of every output.
        auto slewBad = [&](int m) {
          const LibCell* c = sta_.cellOfMacro(m);
          for (size_t p = 0; p < c0->ports.size(); p++) {
            if (c0->ports[p].dir != PinDir::OUTPUT) continue;
            int x = sta_.pinOfPort(i, (int)p), n = x >= 0 ? db_.pins[x].net : -1;
            if (n < 0) continue;
            double lim = sta_.slewLimit(x) * 0.95;
            if (lim > kUnset / 2) continue;
            int q = c->findPort(c0->ports[p].name);
            double in = 0;
            for (int ai : c0->arcsTo[p]) { int f = sta_.pinOfPort(i, c0->arcs[ai].from); if (f >= 0 && !isCheckArc(c0->arcs[ai].type)) in = std::max(in, (double)std::max(C.slew[f][MAX][0], C.slew[f][MAX][1])); }
            double s;
            sta_.cellDelay(*c, q, in, std::max(load[n][0], load[n][1]), &s);
            if (s > lim) return true;
          }
          return false;
        };
        cost0 = eval(m0, bad0);
        best = cost0 - hyst * area(m0);
        for (int m : sz) {
          if (m == m0) continue;
          bool bad;
          double J = eval(m, bad);
          if (J >= best || (bad && !bad0)) continue;
          if (area(m) < area(m0) && slewBad(m)) continue;
          best = J;
          bm = m;
        }
        if (bm != m0) pick[i] = bm;
      }
    }, 48);
    for (int i : V) {
      if (pick[i] < 0) continue;
      const LibCell *a = sta_.cell(i), *b = sta_.cellOfMacro(pick[i]);
      const std::vector<int>& pm = portMatch(a, b);
      for (size_t p = 0; p < a->ports.size(); p++) {
        if (a->ports[p].dir != PinDir::INPUT || a->ports[p].isPG) continue;
        int x = sta_.pinOfPort(i, (int)p), n = x >= 0 ? db_.pins[x].net : -1;
        if (n >= 0) for (int rf = 0; rf < 2; rf++) load[n][rf] += b->ports[pm[p]].cap[rf] - a->ports[p].cap[rf];
      }
      changed++;
    }
  }
  for (size_t i = 0; i < pick.size(); i++) if (pick[i] >= 0) swap((int)i, pick[i]);
  return changed;
}

double Resizer::objective(const RszOptions& o) {
  double w = std::max(0.0, o.setupMargin - sta_.worstSlack(MAX)), t = 0;
  for (int e : sta_.endpoints()) { double s = sta_.endSlack(e, MAX) - o.setupMargin; if (s < 0) t -= s; }
  return usedArea_ / area0_ + 6 * (w / period_ + t / (violRef_ * period_));
}

int Resizer::sizeLagrange(const RszOptions& o, int iterations) {
  std::vector<int> best(db_.insts.size());
  auto save = [&] { for (size_t i = 0; i < db_.insts.size(); i++) best[i] = db_.insts[i].macro; };
  save();
  sta_.updateRequired();
  double bj = objective(o);
  int stall = 0, total = 0;
  for (int k = 0; k < iterations; k++) {
    updatePrices(o);
    computeShare(k == 0 ? 0 : getenv("KEEP") ? atof(getenv("KEEP")) : 0.6);
    computeFlow(o);
    int n = sizeSweep(o);
    sta_.updateRequired();
    double j = objective(o);
    if (getenv("LR_DEBUG")) out("   lr %d: price %.2f changed %d wns %.4f tns %.3f area %.0f J %.4f", k, price_, n, sta_.worstSlack(MAX), sta_.tns(MAX), usedArea_, j);
    if (j < bj - 1e-5) { bj = j; save(); stall = 0; } else stall++;
    if (n == 0 || stall > 14) break;
  }
  for (size_t i = 0; i < best.size(); i++) if (!db_.insts[i].dead && db_.insts[i].macro != best[i]) { swap((int)i, best[i]); total++; }
  sta_.updateRequired();
  return total;
}

}  // namespace hue

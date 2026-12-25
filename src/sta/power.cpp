// Vectorless power estimate: toggle rates are propagated through the cell functions.
#include <algorithm>
#include <cmath>
#include <map>

#include "sta/sta.h"
#include "util/log.h"

namespace hue {

namespace {

// A gate whose inputs change at most once per cycle, all at the same time. Every input is an independent
// chain of zeros and ones with probability pi of a one and ai toggles per ns. Glitches do not count.
void toggleOnce(const std::vector<uint8_t>& one, int n, const double* pi, const double* ai, double period, double& prob, double& act) {
  double next[256], w[256];
  const int size = 1 << n;
  for (int m = 0; m < size; m++) { next[m] = one[m]; w[m] = 1; }
  for (int k = 0; k < n; k++) {
    const double p = std::min(std::max(pi[k], 1e-6), 1 - 1e-6), half = 0.5 * ai[k] * period;
    const double up = std::min(half / (1 - p), 1.0), down = std::min(half / p, 1.0);  // chance to leave 0 and 1
    for (int m = 0; m < size; m++) {
      w[m] *= m >> k & 1 ? p : 1 - p;
      if (m >> k & 1) continue;
      const int h = m | 1 << k;
      const double a = next[m], b = next[h];
      next[m] = a + up * (b - a);    // chance of a one in the next cycle, for a zero at input k now
      next[h] = b + down * (a - b);
    }
  }
  double rise = 0;
  prob = 0;
  for (int m = 0; m < size; m++) if (one[m]) prob += w[m]; else rise += w[m] * next[m];
  act = 2 * rise / period;
}

// A gate with a clock at an input. Every toggle of an input counts by the chance that the output sees it.
void toggleDensity(const std::vector<uint8_t>& one, int n, const double* pi, const double* ai, double& prob, double& act) {
  prob = act = 0;
  for (int m = 0; m < 1 << n; m++) {
    double w = 1;
    for (int k = 0; k < n; k++) w *= m >> k & 1 ? pi[k] : 1 - pi[k];
    if (one[m]) prob += w;
    for (int k = 0; k < n; k++) if (one[m] != one[m ^ 1 << k]) act += w * ai[k];
  }
}

}  // namespace

Sta::PowerReport Sta::computePower(std::vector<Power>* perInst) {
  update();
  Corner& C = corners[0];
  const Library& L = *C.libs[0];
  double vdd = L.voltage > 0 ? L.voltage : 1;
  size_t N = db.pins.size();
  // Toggles per ns and probability of a logic one.
  std::vector<float> act(N, 0), prob(N, 0.5f);
  auto clkPeriodAt = [&](int pin) {
    double p = 0;
    for (auto& a : C.arr[pin]) if (tags_[a.tag].clkEdge >= 0) { double q = sdc.clocks[tags_[a.tag].clkEdge / 2].period; if (q > 0 && (p == 0 || q < p)) p = q; }
    return p;
  };
  double fast = 0;
  for (auto& c : sdc.clocks) if (!c.dead && c.period > 0 && (fast == 0 || c.period < fast)) fast = c.period;
  if (fast == 0) fast = 10;
  // Output of a cell port for every combination of its inputs.
  std::map<std::pair<const LibCell*, int>, std::vector<uint8_t>> tables;
  auto truth = [&](const LibCell* lc, int port, const LibFunc& f, const std::vector<int>& in) -> const std::vector<uint8_t>& {
    auto& t = tables[{lc, port}];
    if (t.empty()) {
      std::vector<int8_t> v(lc->ports.size(), 2);
      for (int m = 0; m < 1 << in.size(); m++) {
        for (size_t k = 0; k < in.size(); k++) v[in[k]] = m >> k & 1;
        t.push_back(f.eval(v) == 1);
      }
    }
    return t;
  };
  if (perInst) perInst->assign(db.insts.size(), Power());
  PowerReport R;
  // Register outputs follow their data pins from the second sweep on.
  for (int sweep = 0; sweep < 8; sweep++) {
    for (int p : levelOrder()) {
      const Pin& P = db.pins[p];
      if (constVal_[p] != 2) { act[p] = 0; prob[p] = constVal_[p]; continue; }
      if (!db.isDriver(p)) {
        int d = P.net >= 0 ? db.netDriver(P.net) : -1;
        if (d >= 0) { act[p] = act[d]; prob[p] = prob[d]; }
        continue;
      }
      if (P.inst < 0) {
        bool ck = clkAtPin_.count(p) > 0;
        double per = ck ? sdc.clocks[clkAtPin_[p][0]].period : clkPeriodAt(p);
        if (per <= 0) per = fast;
        act[p] = (float)(ck ? 2 / per : defaultActivity / per);
        continue;
      }
      const LibCell* lc = cell(P.inst);
      int pt = lc ? portOfPin(p) : -1;
      if (pt < 0) continue;
      if (lc->isICG) {
        // The gated clock runs when the enable is high.
        double ckAct = 0, en = 0.5;
        for (size_t j = 0; j < lc->ports.size(); j++) {
          int x = pinOfPort(P.inst, (int)j);
          if (x < 0) continue;
          if (lc->ports[j].clockGateClock || lc->ports[j].isClock) ckAct = act[x];
          else if (lc->ports[j].clockGateEnable) en = prob[x];
        }
        act[p] = (float)(ckAct * en);
        continue;
      }
      if (lc->isSeq() || lc->isMacro) {
        double per = 0, dAct = -1;
        for (int x : db.insts[P.inst].pins) {
          if (isRegClk(x)) { double q = clkPeriodAt(x); if (q > 0) per = q; }
          else if (const LibPort* lp = port(x)) if (lp->dir == PinDir::INPUT && !lp->isPG && lp->name == "D") { dAct = act[x]; prob[p] = prob[x]; }
        }
        if (per <= 0) per = fast;
        // The output changes at most once per cycle, and only as often as the data has two values.
        double lim = 2 * std::min(prob[p], 1 - prob[p]) / per;
        act[p] = (float)(sweep == 0 || dAct < 0 ? defaultActivity / per : std::min(dAct, lim));
        continue;
      }
      const LibFunc& f = lc->ports[pt].func;
      if (f.empty()) { act[p] = (float)(defaultActivity / fast); continue; }
      std::vector<int> in;
      f.vars(in);
      if (in.size() > 8) { act[p] = (float)(defaultActivity / fast); continue; }
      const std::vector<uint8_t>& one = truth(lc, pt, f, in);
      double pi[8], ai[8], p1 = 0, tog = 0;
      bool clocked = false;
      for (size_t k = 0; k < in.size(); k++) {
        const int x = pinOfPort(P.inst, in[k]);
        pi[k] = x >= 0 ? prob[x] : 0.5;
        ai[k] = x >= 0 ? act[x] : 0;
        clocked |= ai[k] * fast > 1.001;
      }
      if (clocked) toggleDensity(one, (int)in.size(), pi, ai, p1, tog);
      else toggleOnce(one, (int)in.size(), pi, ai, fast, p1, tog);
      prob[p] = (float)p1;
      act[p] = (float)tog;
    }
  }
  for (size_t i = 0; i < db.insts.size(); i++) {
    if (db.insts[i].dead) continue;
    const LibCell* lc = cell((int)i);
    if (!lc) continue;
    double sw = 0, in = 0;
    bool clkCell = false;
    for (size_t t = 0; t < lc->ports.size(); t++) {
      int p = pinOfPort((int)i, (int)t);
      if (p < 0 || db.pins[p].net < 0 || lc->ports[t].isPG) continue;
      if (lc->ports[t].dir == PinDir::OUTPUT) {
        double c = 0.5 * (C.net[db.pins[p].net].c[0] + C.net[db.pins[p].net].c[1]);
        sw += 0.5 * c * vdd * vdd * act[p];  // pF * V^2 / ns = mW
        for (auto& a : C.arr[p]) clkCell |= tags_[a.tag].isClk;
      }
    }
    // Internal power: average the related-pin tables of a port.
    std::unordered_map<int, std::pair<double, int>> perPort;
    for (auto& pw : lc->power) {
      int p = pinOfPort((int)i, pw.port);
      if (p < 0 || db.pins[p].net < 0) continue;
      int rel = pw.related >= 0 ? pinOfPort((int)i, pw.related) : -1;
      double s = lc->ports[pw.port].dir == PinDir::OUTPUT ? (rel >= 0 ? C.slew[rel][MAX][0] : 0.05) : C.slew[p][MAX][0];
      double load = lc->ports[pw.port].dir == PinDir::OUTPUT ? C.net[db.pins[p].net].c[0] : 0;
      double e = 0;
      int k = 0;
      for (int rf = 0; rf < 2; rf++) if (!pw.e[rf].empty()) { e += pw.e[rf].eval(s, load); k++; }
      if (!k) continue;
      auto& q = perPort[pw.port];
      q.first += e / k;
      q.second++;
    }
    for (auto& q : perPort) in += q.second.first / q.second.second * act[pinOfPort((int)i, q.first)];
    double lk = lc->leakage;
    Power* g = lc->isMacro ? &R.macro : clkCell ? &R.clock : lc->isSeq() ? &R.seq : &R.comb;
    for (Power* x : {g, &R.total}) { x->internal += in; x->switching += sw; x->leakage += lk; }
    if (perInst) (*perInst)[i] = {in, sw, lk};
  }
  // Switching power of nets driven by input ports.
  for (auto& P : db.ports) {
    if (P.dead || P.dir != PinDir::INPUT || isPG(P.use)) continue;
    int n = db.pins[P.pin].net;
    if (n < 0) continue;
    double c = 0.5 * (C.net[n].c[0] + C.net[n].c[1]), w = 0.5 * c * vdd * vdd * act[P.pin];
    (clkAtPin_.count(P.pin) ? R.clock : R.comb).switching += w;
    R.total.switching += w;
  }
  return R;
}

}  // namespace hue

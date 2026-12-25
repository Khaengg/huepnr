// Setup and hold repair, area recovery.
#include <algorithm>
#include <cmath>
#include <set>

#include "rsz/rsz.h"
#include "util/log.h"
#include "util/parallel.h"

namespace hue {

double Resizer::upstream(int pin, double dCap) {
  int n = db_.pins[pin].net;
  if (n < 0 || dCap == 0) return 0;
  int d = db_.netDriver(n);
  if (d < 0) return 0;
  int i = db_.pins[d].inst;
  if (i < 0) return 0;
  const LibCell* lc = sta_.cell(i);
  int op = lc ? sta_.portOfPin(d) : -1;
  if (op < 0) return 0;
  double s = 0;
  for (int ai : lc->arcsTo[op]) { int f = sta_.pinOfPort(i, lc->arcs[ai].from); if (f >= 0 && !isCheckArc(lc->arcs[ai].type)) s = std::max(s, (double)sta_.pinSlew(f)); }
  double c = sta_.netCap(n), s0, s1;
  double d0 = sta_.cellDelay(*lc, op, s, c, &s0), d1 = sta_.cellDelay(*lc, op, s, std::max(0.0, c + dCap), &s1);
  return d1 - d0 + slewGain_ * (s1 - s0);
}

// The size of a cell that improves the worst slack around it the most.
Resizer::Move Resizer::bestSize(int i, double margin) {
  Move best;
  const Inst& I = db_.insts[i];
  if (I.dead || I.dontTouch || I.stat == PStat::FIXED) return best;
  const LibCell* cur = sta_.cell(i);
  const std::vector<int>& sz = sizes(I.macro);
  if (!cur || sz.size() < 2) return best;
  // The output with the worst slack decides.
  int o = -1;
  double so = kUnset;
  for (size_t p = 0; p < cur->ports.size(); p++) {
    if (cur->ports[p].dir != PinDir::OUTPUT) continue;
    int x = sta_.pinOfPort(i, (int)p);
    if (x < 0 || db_.pins[x].net < 0) continue;
    double s = sta_.pinSlack(x, MAX);
    if (s < so) { so = s; o = (int)p; }
  }
  if (o < 0 || so >= margin) return best;
  int net = db_.pins[sta_.pinOfPort(i, o)].net;
  double load = sta_.netCap(net);
  struct In { int port, pin; double arr, slew, others; bool arc; };
  std::vector<In> in;
  double siblings = kUnset;
  for (size_t p = 0; p < cur->ports.size(); p++) {
    if (cur->ports[p].dir != PinDir::INPUT || cur->ports[p].isPG) continue;
    int x = sta_.pinOfPort(i, (int)p);
    if (x < 0 || db_.pins[x].net < 0) continue;
    In k{(int)p, x, 0, sta_.pinSlew(x), kUnset, false};
    for (int ai : cur->arcsFrom[p]) if (cur->arcs[ai].to == o && !isCheckArc(cur->arcs[ai].type)) k.arc = true;
    k.arr = sta_.pinArrival(x, MAX);
    if (k.arr < -kUnset / 2) k.arc = false;
    const Net& N = db_.nets[db_.pins[x].net];
    if (sta_.isClockPin(x)) k.others = kUnset;
    else if (N.pins.size() <= 80) { for (int w : N.pins) if (w != x && !db_.isDriver(w)) k.others = std::min(k.others, (double)sta_.pinSlack(w, MAX)); }
    else { int d = db_.netDriver(db_.pins[x].net); if (d >= 0) k.others = sta_.pinSlack(d, MAX); }
    siblings = std::min(siblings, k.others);
    in.push_back(k);
  }
  auto outTime = [&](const LibCell& c, int op, const std::vector<double>* up, double& slew) {
    double t = -kUnset;
    slew = 0;
    for (size_t k = 0; k < in.size(); k++) {
      if (!in[k].arc) continue;
      int fp = &c == cur ? in[k].port : c.findPort(cur->ports[in[k].port].name);
      double s;
      double d = sta_.cellDelay(c, op, in[k].slew, load, &s, fp);
      t = std::max(t, in[k].arr + d + (up ? (*up)[k] : 0));
      slew = std::max(slew, s);
    }
    return t;
  };
  double s0;
  double t0 = outTime(*cur, o, nullptr, s0);
  if (t0 < -kUnset / 2) return best;
  double before = std::min(so, siblings);
  std::vector<double> up(in.size());
  for (int m : sz) {
    if (m == I.macro) continue;
    const LibCell* c = sta_.cellOfMacro(m);
    int op = c->findPort(cur->ports[o].name);
    if (op < 0 || (c->ports[op].maxCap > 0 && load > capKeep_ * c->ports[op].maxCap)) continue;
    double after = kUnset;
    for (size_t k = 0; k < in.size(); k++) {
      const LibPort &a = cur->ports[in[k].port], &b = c->ports[c->findPort(a.name)];
      up[k] = sta_.isClockPin(in[k].pin) ? 0 : upstream(in[k].pin, std::max(b.cap[0], b.cap[1]) - std::max(a.cap[0], a.cap[1]));
      if (up[k] > 0) after = std::min(after, in[k].others - up[k]);
      else after = std::min(after, in[k].others);
    }
    double s1, t1 = outTime(*c, op, &up, s1);
    after = std::min(after, so + (t0 - t1) + slewGain_ * (s0 - s1));
    double g = after - before - 1e-3 * slewTyp_ * (area(m) - area(I.macro)) / bufs_[0].area;
    if (g > best.gain) { best.gain = g; best.inst = i; best.macro = m; }
  }
  return best;
}

// Moves late nets to the fast ones of equivalent input pins.
int Resizer::pinBatch(const RszOptions& o) {
  sta_.updateRequired();
  computeFlow(o);
  struct Job { double gain; int inst; std::vector<std::pair<int, int>> sw; };
  for (auto& I : db_.insts) if (!I.dead) if (const LibCell* lc = sta_.cellOfMacro(I.macro)) commuting(lc);
  std::vector<Job> jobs(db_.insts.size());
  const double unit = area0_ / period_;
  parallelDynamic((int)db_.insts.size(), [&](int i, int) {
    const Inst& I = db_.insts[i];
    jobs[i].gain = 0;
    const LibCell* lc = I.dead || I.dontTouch ? nullptr : sta_.cell(i);
    if (!lc) return;
    const auto& groups = comm_.at(lc);
    if (groups.empty()) return;
    int op = -1, u = -1;
    for (size_t p = 0; p < lc->ports.size(); p++) if (lc->ports[p].dir == PinDir::OUTPUT) { op = (int)p; u = sta_.pinOfPort(i, op); }
    if (u < 0 || db_.pins[u].net < 0 || flow_[u][0] + flow_[u][1] < 1e-4 * unit) return;
    double load = sta_.netCap(db_.pins[u].net), before = -kUnset, after = -kUnset;
    struct In { int pin, port; double arr, slew; };
    for (auto& g : groups) {
      std::vector<In> in;
      for (int pt : g) {
        int q = sta_.pinOfPort(i, pt);
        if (q < 0 || db_.pins[q].net < 0) return;
        double a = sta_.pinArrival(q, MAX);
        in.push_back({q, pt, a < -kUnset / 2 ? -kUnset : a, sta_.pinSlew(q)});
      }
      double sl = 0;
      for (auto& x : in) if (x.arr > -kUnset / 2) sl = std::max(sl, x.slew);
      std::vector<std::pair<double, int>> pins;  // delay through the pin
      for (size_t k = 0; k < in.size(); k++) pins.emplace_back(sta_.cellDelay(*lc, op, sl, load, nullptr, in[k].port), (int)k);
      for (size_t k = 0; k < in.size(); k++) if (in[k].arr > -kUnset / 2) before = std::max(before, in[k].arr + pins[k].first);
      std::vector<int> nets(in.size());
      for (size_t k = 0; k < in.size(); k++) nets[k] = (int)k;
      std::stable_sort(nets.begin(), nets.end(), [&](int a, int b) { return in[a].arr > in[b].arr; });
      std::stable_sort(pins.begin(), pins.end(), [](const std::pair<double, int>& a, const std::pair<double, int>& b) { return a.first < b.first; });
      std::vector<int> at(in.size());  // which net sits on a pin now
      for (size_t k = 0; k < in.size(); k++) at[k] = (int)k;
      for (size_t k = 0; k < in.size(); k++) {
        if (in[nets[k]].arr > -kUnset / 2) after = std::max(after, in[nets[k]].arr + pins[k].first);
        int to = pins[k].second, from = (int)(std::find(at.begin(), at.end(), nets[k]) - at.begin());
        if (from != to) { jobs[i].sw.emplace_back(in[from].pin, in[to].pin); std::swap(at[from], at[to]); }
      }
    }
    if (jobs[i].sw.empty() || before - after < 2e-3 * slewTyp_) { jobs[i].sw.clear(); return; }
    jobs[i].inst = i;
    jobs[i].gain = (before - after) * (flow_[u][0] + flow_[u][1]);
  }, 64);
  std::vector<Job*> q;
  for (auto& j : jobs) if (!j.sw.empty()) q.push_back(&j);
  if (q.empty()) return 0;
  std::sort(q.begin(), q.end(), [](const Job* a, const Job* b) { return a->gain != b->gain ? a->gain > b->gain : a->inst < b->inst; });
  double c0 = objective(o);
  for (size_t lim = q.size(); lim > 0; lim /= 8) {
    size_t mark = log_.size();
    for (size_t k = 0; k < lim; k++) for (auto& s : q[k]->sw) swapPins(s.first, s.second);
    if (objective(o) < c0 - 1e-6) { st_.swapped += (int)lim; return (int)lim; }
    undo(mark);
  }
  return 0;
}

// Rebuilds many critical nets with buffers at once. The price of the slack at a driver decides how
// much buffer area its gain is worth.
int Resizer::bufferBatch(const RszOptions& o) {
  sta_.updateRequired();
  computeShare(0);  // the batch before may have added pins
  computeFlow(o);
  const double unit = area0_ / period_;
  std::vector<int> nets;
  for (size_t n = 0; n < db_.nets.size(); n++) {
    const Net& N = db_.nets[n];
    if (N.dead || isPG(N.use) || N.use == Use::TIEOFF || N.dontTouch || N.pins.size() < 2) continue;
    int d = db_.netDriver((int)n);
    if (d < 0 || sta_.isClockPin(d) || flow_[d][0] + flow_[d][1] < 1e-4 * unit) continue;
    nets.push_back((int)n);
  }
  struct Cand { double gain; int net; Plan p; };
  std::vector<Cand> c(nets.size());
  parallelDynamic((int)nets.size(), [&](int k, int) {
    int n = nets[k], d = db_.netDriver(n);
    double f = flow_[d][0] + flow_[d][1], now = kUnset;
    c[k].net = n;
    c[k].gain = 0;
    for (int p : db_.nets[n].pins) if (!db_.isDriver(p)) now = std::min(now, (double)sta_.pinSlack(p, MAX));
    c[k].p = plan(n, TIMING, o, false, 1 / f);
    if (c[k].p.ok && c[k].p.area > 0) c[k].gain = f * (c[k].p.slack - now - 0.02 * slewTyp_) - c[k].p.area;
    if (c[k].gain <= 0) c[k].p = Plan();
  }, 4);
  std::vector<Cand*> q;
  for (auto& x : c) if (x.p.ok) q.push_back(&x);
  if (q.empty()) return 0;
  std::sort(q.begin(), q.end(), [](const Cand* a, const Cand* b) { return a->gain != b->gain ? a->gain > b->gain : a->net < b->net; });
  double c0 = objective(o);
  for (int tries = 0; tries < 3; tries++) {
    // Neighbouring nets change each other's slack, so only one of them is rebuilt per batch.
    std::vector<char> lock(db_.insts.size(), 0);
    size_t mark = log_.size(), lim = tries == 0 ? q.size() : tries == 1 ? (q.size() + 3) / 4 : (q.size() + 15) / 16;
    int made = 0;
    for (size_t k = 0; k < lim; k++) {
      bool ok = areaLeft(o, q[k]->p.area);
      for (int p : db_.nets[q[k]->net].pins) if (db_.pins[p].inst >= 0 && lock[db_.pins[p].inst]) ok = false;
      if (!ok) continue;
      for (int p : db_.nets[q[k]->net].pins) if (db_.pins[p].inst >= 0) lock[db_.pins[p].inst] = 1;
      made += apply(q[k]->net, q[k]->p, "tbuf");
    }
    if (objective(o) < c0 - 1e-6) { st_.buffers += made; return made; }
    undo(mark);
    if (lim < 4) break;
  }
  return 0;
}

// Tries single changes along the worst path of one endpoint with exact timing.
int Resizer::fixPath(int end, const RszOptions& o) {
  sta_.updateRequired();
  TimingPath P;
  if (!sta_.worstPathTo(end, MAX, P)) return 0;
  struct Try { double gain; int kind, inst, macro, p, q; Plan plan; };
  std::vector<Try> t;
  std::set<int> seen;
  int prev = -1;
  for (auto& x : P.points) {
    int pin = x.pin;
    if (x.isClk) { prev = pin; continue; }
    int i = db_.pins[pin].inst;
    if (!db_.isDriver(pin)) { prev = pin; continue; }
    int n = db_.pins[pin].net;
    if (i >= 0 && o.sizing && seen.insert(i).second) {
      Move m = bestSize(i, kUnset);
      if (m.inst >= 0) { Try k{}; k.gain = m.gain; k.kind = 0; k.inst = i; k.macro = m.macro; t.push_back(k); }
    }
    if (n >= 0 && o.buffering && !db_.nets[n].dontTouch && db_.nets[n].pins.size() >= 2) {
      double now = kUnset;
      for (int p : db_.nets[n].pins) if (!db_.isDriver(p)) now = std::min(now, (double)sta_.pinSlack(p, MAX));
      Plan p = plan(n, TIMING, o, false);
      if (p.ok && p.area > 0 && p.slack - now > 0.01 * slewTyp_) { Try k{}; k.gain = p.slack - now; k.kind = 1; k.inst = n; k.plan = std::move(p); t.push_back(std::move(k)); }
    }
    if (i >= 0 && o.pinSwap && prev >= 0 && db_.pins[prev].inst == i && !db_.insts[i].dontTouch) {
      const LibCell* lc = sta_.cell(i);
      int ip = sta_.portOfPin(prev), op = sta_.portOfPin(pin);
      if (lc && ip >= 0 && op >= 0) for (auto& g : commuting(lc)) {
        if (std::find(g.begin(), g.end(), ip) == g.end()) continue;
        double load = n >= 0 ? sta_.netCap(n) : 0, s = sta_.pinSlew(prev);
        double d0 = sta_.cellDelay(*lc, op, s, load, nullptr, ip);
        for (int j : g) {
          int q = j == ip ? -1 : sta_.pinOfPort(i, j);
          if (q < 0 || db_.pins[q].net < 0 || sta_.pinArrival(q, MAX) >= sta_.pinArrival(prev, MAX)) continue;
          double d1 = sta_.cellDelay(*lc, op, s, load, nullptr, j);
          if (d0 - d1 > 0.002 * slewTyp_) { Try k{}; k.gain = d0 - d1; k.kind = 2; k.inst = i; k.p = prev; k.q = q; t.push_back(k); }
        }
      }
    }
    prev = pin;
  }
  std::sort(t.begin(), t.end(), [](const Try& a, const Try& b) { return a.gain > b.gain; });
  double w0 = sta_.worstSlack(MAX), n0 = sta_.tns(MAX), e0 = sta_.endSlack(end, MAX);
  int tried = 0;
  for (auto& k : t) {
    if (++tried > 12) break;
    size_t mark = log_.size();
    int made = 0;
    if (k.kind == 0) { if (!areaLeft(o, area(k.macro) - area(db_.insts[k.inst].macro))) continue; swap(k.inst, k.macro); }
    else if (k.kind == 1) { if (!areaLeft(o, k.plan.area)) continue; made = apply(k.inst, k.plan, "tbuf"); }
    else swapPins(k.p, k.q);
    double w1 = sta_.worstSlack(MAX), n1 = sta_.tns(MAX), e1 = sta_.endSlack(end, MAX);
    bool better = e1 > e0 + 1e-6 && w1 >= w0 - 1e-6 && (w1 > w0 + 1e-6 || n1 >= n0 - 1e-6 || (o.setupMargin > 0 && n1 >= n0 - 1e-6));
    if (better) {
      if (k.kind == 0) st_.resized++;
      else if (k.kind == 1) st_.buffers += made;
      else st_.swapped++;
      return 1;
    }
    undo(mark);
  }
  return 0;
}

int Resizer::repairSetup(const RszOptions& o) {
  Timer tm;
  prepare(o);
  sta_.updateRequired();
  double w0 = sta_.worstSlack(MAX), t0 = sta_.tns(MAX);
  int v0 = sta_.violations(MAX);
  double a0 = usedArea_;
  if (w0 >= o.setupMargin) {
    if (o.verbose) info("RSZ", 11, "repair_timing -setup: worst slack %.4f, nothing to do", w0 / sta_.timeUnit);
    return 0;
  }
  if (o.verbose) out("  %-10s %10s %12s %8s %9s %9s %9s", "step", "wns", "tns", "paths", "resized", "buffers", "area");
  auto line = [&](const char* s) {
    if (o.verbose) out("  %-10s %10.4f %12.3f %8d %9d %9d %9.0f", s, sta_.wns(MAX) / sta_.timeUnit, sta_.tns(MAX) / sta_.timeUnit, sta_.violations(MAX), st_.resized, st_.buffers, usedArea_);
  };
  line("start");
  startPrices();
  const int rounds = o.maxPasses > 0 ? o.maxPasses : 6;
  double last = objective(o);
  for (int r = 0; r < rounds && !o.postRoute; r++) {
    if (o.sizing) st_.resized += sizeLagrange(o, r == 0 ? 20 : 12);
    else computeShare(0);
    if (o.pinSwap) pinBatch(o);
    if (o.buffering) for (int k = 0; k < 4 && bufferBatch(o) > 3; k++) {}
    line(strf("round %d", r + 1).c_str());
    double j = objective(o);
    if (j > last - 2e-3 * last) break;
    last = j;
  }
  if (o.sizing && !o.postRoute) { st_.resized += sizeLagrange(o, 20); line("size"); }
  // The worst paths one by one, with exact timing for every change.
  std::set<int> stuck;
  const uint64_t limit = sta_.work() + 1000000 + 150 * (uint64_t)db_.insts.size();  // a few seconds
  int fails = 0;
  while (sta_.work() < limit && fails < 12) {
    int e = -1;
    double ws = o.setupMargin;
    for (int p : sta_.endpoints()) { double s = sta_.endSlack(p, MAX); if (s < ws && !stuck.count(p)) { ws = s; e = p; } }
    if (e < 0) break;
    if (fixPath(e, o)) fails = 0;
    else { stuck.insert(e); fails++; }
  }
  line("paths");
  if (o.verbose) info("RSZ", 12, "repair_timing -setup: wns %.4f -> %.4f, tns %.3f -> %.3f, violating endpoints %d -> %d, %d resized, %d buffers, %d pin swaps, area %+.1f%%, %.1fs", w0 / sta_.timeUnit, sta_.worstSlack(MAX) / sta_.timeUnit, t0 / sta_.timeUnit, sta_.tns(MAX) / sta_.timeUnit, v0, sta_.violations(MAX), st_.resized, st_.buffers, st_.swapped, 100 * (usedArea_ / a0 - 1), tm.sec());
  warnIfFull(o, sta_.worstSlack(MAX) < 0);
  commit();
  return st_.resized + st_.buffers + st_.swapped;
}

int Resizer::repairHold(const RszOptions& o) {
  Timer tm;
  prepare(o);
  sta_.updateRequired();
  double w0 = sta_.worstSlack(MIN), t0 = sta_.tns(MIN);
  int v0 = (int)sta_.violatingEndpoints(MIN, o.holdMargin).size();
  if (v0 == 0) {
    if (o.verbose) info("RSZ", 13, "repair_timing -hold: worst slack %.4f, nothing to do", w0 / sta_.timeUnit);
    return 0;
  }
  minDelay_ = kUnset;
  for (auto& b : holdBufs_) minDelay_ = std::min(minDelay_, sta_.cellDelay(*b.lc, b.lc->bufOut, slewTyp_, 2 * b.cin));
  int cells = db_.liveInsts(), maxBuf = (int)(cells * o.maxBufferPercent / 100) + 10;
  double a0 = usedArea_;
  int blocked = 0;
  for (int pass = 0; pass < 30; pass++) {
    sta_.updateRequired();
    std::vector<int> ends = sta_.violatingEndpoints(MIN, o.holdMargin);
    if (ends.empty()) break;
    // Loads that get a buffer, grouped by net. Usually that is the endpoint. When a slow path ends
    // there too, the place is searched along the fast path, where the slow one does not pass.
    struct Need { double need = 0; std::vector<int> pins; };
    std::map<int, Need> byNet;
    auto roomOf = [&](int p) { return o.allowSetupViolations ? kUnset : (double)sta_.pinSlack(p, MAX) - o.setupMargin; };
    const double least = 0.5 * minDelay_;
    blocked = 0;
    std::set<int> taken;
    for (int e : ends) {
      double need = o.holdMargin - sta_.endSlack(e, MIN);
      int at = -1;
      if (roomOf(e) > std::max(least, std::min(need, 2 * minDelay_))) at = e;
      else {
        TimingPath P;
        if (sta_.worstPathTo(e, MIN, P))
          for (size_t k = P.points.size(); k-- > 0;) {
            int p = P.points[k].pin;
            if (P.points[k].isClk) break;
            if (db_.isDriver(p) || p == e || db_.pins[p].inst < 0) continue;
            if (roomOf(p) > std::max(least, std::min(need, 2 * minDelay_))) { at = p; break; }
          }
      }
      if (at < 0 || db_.pins[at].net < 0) { blocked++; continue; }
      if (!taken.insert(at).second) continue;
      Need& N = byNet[db_.pins[at].net];
      N.need = std::max(N.need, need);
      N.pins.push_back(at);
    }
    int made = 0;
    struct Group { int net; double need; std::vector<int> pins; };
    std::vector<Group> work;
    for (auto& kv : byNet) if (!db_.nets[kv.first].dontTouch) work.push_back({kv.first, kv.second.need, kv.second.pins});
    while (!work.empty() && st_.buffers < maxBuf) {
      Group g = std::move(work.back());
      work.pop_back();
      double room = kUnset, cl = 0;
      Rect box = Rect::empty();
      for (int p : g.pins) {
        room = std::min(room, roomOf(p));
        cl += std::max(sta_.pinCap(p, 0), sta_.pinCap(p, 1));
        if (db_.pinPlaced(p)) box.merge(db_.pinLoc(p));
      }
      if (box.isEmpty()) continue;
      cl += (db_.toUm(box.w()) + db_.toUm(box.h())) * sta_.par.wireOf(db_.pins[g.pins[0]].net).c;
      double slew = sta_.pinSlew(g.pins[0], MIN), slewMax = sta_.slewLimit(g.pins[0]) * slewKeep_;
      const Buf* pick = nullptr;
      double pd = 0;
      bool fits = false;  // some buffer can drive all of the loads
      for (auto& b : holdBufs_) {
        if (b.maxCap > 0 && cl > b.maxCap * capKeep_) continue;
        // The fast edge counts for hold, the slow one for setup.
        double s, dmax = sta_.cellDelay(*b.lc, b.lc->bufOut, slew, cl, &s), dmin = kUnset;
        if (slewMax > 0 && s > slewMax) continue;
        fits = true;
        for (int ai : b.lc->arcsTo[b.lc->bufOut]) for (int rf = 0; rf < 2; rf++) { double x, y; if (b.lc->arcs[ai].delay[rf].empty()) continue; sta_.gateDelay(*b.lc, b.lc->arcs[ai], rf, slew, cl, x, y); dmin = std::min(dmin, x); }
        if (dmax > room) continue;
        // Enough delay with the least area; otherwise the most delay per area.
        bool enough = dmin >= g.need, had = pick && pd >= g.need;
        bool better = !pick || (enough && !had) || (enough && had && b.area < pick->area) || (!enough && !had && dmin / b.area > pd / pick->area);
        if (better) { pick = &b; pd = dmin; }
      }
      if (!fits && g.pins.size() > 1) {  // too much load for one buffer: halves
        bool wide = box.w() >= box.h();
        std::sort(g.pins.begin(), g.pins.end(), [&](int a, int b) { Point p = db_.pinLoc(a), q = db_.pinLoc(b); return wide ? (p.x != q.x ? p.x < q.x : a < b) : (p.y != q.y ? p.y < q.y : a < b); });
        size_t h = g.pins.size() / 2;
        work.push_back({g.net, g.need, std::vector<int>(g.pins.begin(), g.pins.begin() + h)});
        work.push_back({g.net, g.need, std::vector<int>(g.pins.begin() + h, g.pins.end())});
        continue;
      }
      if (!pick) { blocked += (int)g.pins.size(); continue; }
      if (!areaLeft(o, pick->area)) continue;
      insertBuffer(g.net, g.pins, pick->macro, box.center(), "hold");
      made++;
      st_.buffers++;
    }
    if (!made) break;
  }
  if (o.verbose) {
    info("RSZ", 14, "repair_timing -hold: worst slack %.4f -> %.4f, tns %.3f -> %.3f, violating endpoints %d -> %d, %d buffers, area %+.1f%%, setup wns %.4f, %.1fs", w0 / sta_.timeUnit, sta_.worstSlack(MIN) / sta_.timeUnit, t0 / sta_.timeUnit, sta_.tns(MIN) / sta_.timeUnit, v0, (int)sta_.violatingEndpoints(MIN, o.holdMargin).size(), st_.buffers, 100 * (usedArea_ / a0 - 1), sta_.wns(MAX) / sta_.timeUnit, tm.sec());
    if (blocked) warn("RSZ", 15, "%d endpoints have no setup slack for hold buffers", blocked);
  }
  warnIfFull(o, sta_.worstSlack(MIN) < o.holdMargin);
  commit();
  return st_.buffers;
}

double Resizer::recoverArea(const RszOptions& o) {
  Timer tm;
  prepare(o);
  double a0 = usedArea_, w0 = sta_.worstSlack(MAX), t0 = sta_.tns(MAX);
  int total = 0;
  for (int pass = 0; pass < 6; pass++) {
    sta_.updateRequired();
    std::vector<Move> mv(db_.insts.size());
    parallelDynamic((int)db_.insts.size(), [&](int i, int) {
      const Inst& I = db_.insts[i];
      const LibCell* c = I.dead ? nullptr : sta_.cell(i);
      if (!c || I.dontTouch || I.stat == PStat::FIXED || c->isICG) return;
      const std::vector<int>& sz = sizes(I.macro);
      if (sz.size() < 2) return;
      double cur = area(I.macro), bestA = cur;
      for (int m : sz) {
        if (area(m) >= bestA) continue;
        const LibCell* t = sta_.cellOfMacro(m);
        bool ok = true;
        double inc = 0;
        for (size_t p = 0; p < c->ports.size() && ok; p++) {
          if (c->ports[p].isPG) continue;
          int x = sta_.pinOfPort(i, (int)p), q = t->findPort(c->ports[p].name);
          if (x < 0 || db_.pins[x].net < 0) continue;
          if (q < 0) { ok = false; break; }
          if (c->ports[p].dir == PinDir::INPUT) { if (std::max(t->ports[q].cap[0], t->ports[q].cap[1]) > 1.001 * std::max(c->ports[p].cap[0], c->ports[p].cap[1])) ok = false; continue; }
          double load = sta_.netCap(db_.pins[x].net), in = 0;
          for (int ai : c->arcsTo[p]) { int f = sta_.pinOfPort(i, c->arcs[ai].from); if (f >= 0) in = std::max(in, (double)sta_.pinSlew(f)); }
          double s0, s1, d0 = sta_.cellDelay(*c, (int)p, in, load, &s0), d1 = sta_.cellDelay(*t, q, in, load, &s1);
          inc = std::max(0.0, d1 - d0 + slewGain_ * (s1 - s0));
          double sl = sta_.pinSlack(x, MAX) - o.setupMargin;
          if (sl > kUnset / 4) sl = 0.5 * kUnset;
          if ((t->ports[q].maxCap > 0 && load > 0.85 * capKeep_ * t->ports[q].maxCap) || s1 > std::min(0.8 * slewKeep_ * sta_.slewLimit(x), std::max(s0, 6 * slewTyp_)) || inc > 0.3 * sl) ok = false;
        }
        if (ok) { bestA = area(m); mv[i].inst = i; mv[i].macro = m; mv[i].gain = cur - bestA; }
      }
    }, 64);
    std::vector<Move> q;
    for (auto& m : mv) if (m.inst >= 0) q.push_back(m);
    if (q.empty()) break;
    std::sort(q.begin(), q.end(), [](const Move& a, const Move& b) { return a.gain != b.gain ? a.gain > b.gain : a.inst < b.inst; });
    // Never two cells on one net in a round, so the slack is spent once.
    std::vector<char> lock(db_.nets.size(), 0);
    size_t mark = log_.size();
    int n = 0;
    for (auto& m : q) {
      bool ok = true;
      for (int p : db_.insts[m.inst].pins) { int w = db_.pins[p].net; if (w >= 0 && !db_.isPGNet(w) && lock[w]) ok = false; }
      if (!ok) continue;
      for (int p : db_.insts[m.inst].pins) { int w = db_.pins[p].net; if (w >= 0 && !db_.isPGNet(w) && !sta_.isClockNet(w)) lock[w] = 1; }
      swap(m.inst, m.macro);
      n++;
    }
    if (sta_.worstSlack(MAX) < std::min(w0, o.setupMargin) - 1e-6 || sta_.tns(MAX) < t0 - 1e-6 || sta_.worstSlack(MIN) < o.holdMargin - 1e-6) { undo(mark); break; }
    total += n;
    if (n < 10) break;
  }
  double saved = a0 - usedArea_;
  if (o.verbose) info("RSZ", 16, "area recovery: %d cells made smaller, area -%.1f%%, wns %.4f, %.1fs", total, 100 * saved / a0, sta_.wns(MAX) / sta_.timeUnit, tm.sec());
  commit();
  return saved;
}

}  // namespace hue

#include "sta/sta.h"

#include <cmath>
#include <queue>

#include "util/log.h"
#include "util/parallel.h"

namespace hue {

static std::mutex g_tagMu;

Sta::Sta(Db& d) : db(d), par(d), tagMu_(&g_tagMu) {
  defineCorner("default");
  excStates_.push_back({});
  excIdx_[{}] = 0;
}

int Sta::defineCorner(const std::string& name) {
  int c = findCorner(name);
  if (c >= 0) return c;
  if (corners.size() == 1 && corners[0].name == "default" && corners[0].libs.empty()) { corners[0].name = name; return 0; }
  corners.emplace_back();
  corners.back().name = name;
  invalidate();
  return (int)corners.size() - 1;
}
int Sta::findCorner(const std::string& name) const {
  for (size_t i = 0; i < corners.size(); i++) if (corners[i].name == name) return (int)i;
  return -1;
}

void Sta::addLiberty(const std::string& file, int corner) {
  Timer t;
  std::unique_ptr<Library> l = readLiberty(file);
  if (!hasLib()) { timeUnit = l->timeUnit; capUnit = l->capUnit; resUnit = l->resUnit; powerUnit = l->powerUnit; }
  int added = 0;
  if (!db.linked)
    for (auto& cp : l->cells) {
      const LibCell& c = *cp;
      if (db.findMacro(c.name) >= 0) continue;
      Macro m;
      m.name = c.name;
      m.fromLiberty = true;
      for (auto& p : c.ports) {
        if (p.dir == PinDir::FEEDTHRU) continue;
        MTerm mt;
        mt.name = p.name;
        mt.dir = p.dir;
        mt.use = p.isPG ? (p.name.find("GND") != std::string::npos || p.name.find("VSS") != std::string::npos ? Use::GROUND : Use::POWER) : Use::SIGNAL;
        m.termIdx[mt.name] = (int)m.terms.size();
        m.terms.push_back(mt);
      }
      db.addMacro(std::move(m));
      added++;
    }
  info("LIB", 2, "%s: library %s, %d cells, corner %s, %.2fs", file.substr(file.rfind('/') + 1).c_str(), l->name.c_str(), (int)l->cells.size(),
       corners[corner].name.c_str(), t.sec());
  corners[corner].libs.push_back(std::move(l));
  for (auto& c : corners) c.cellOf.clear();
  invalidate();
}

void Sta::bindMacros() {
  for (auto& c : corners) {
    size_t n = db.macros.size();
    if (c.cellOf.size() == n) continue;
    size_t from = c.cellOf.size();
    c.cellOf.resize(n, nullptr);
    c.portToTerm.resize(n);
    c.termToPort.resize(n);
    for (size_t m = from; m < n; m++) {
      LibCell* lc = c.find(db.macros[m].name);
      c.cellOf[m] = lc;
      if (!lc) continue;
      c.portToTerm[m].assign(lc->ports.size(), -1);
      c.termToPort[m].assign(db.macros[m].terms.size(), -1);
      for (size_t p = 0; p < lc->ports.size(); p++) {
        int t = db.macros[m].findTerm(lc->ports[p].name);
        c.portToTerm[m][p] = t;
        if (t >= 0) c.termToPort[m][t] = (int)p;
      }
    }
  }
}

const LibCell* Sta::cellOfMacro(int macro, int c) const {
  if (corners[c].cellOf.size() <= (size_t)macro) const_cast<Sta*>(this)->bindMacros();
  return corners[c].cellOf[macro];
}
int Sta::portOfPin(int pin, int c) const {
  const Pin& p = db.pins[pin];
  if (p.inst < 0) return -1;
  int m = db.insts[p.inst].macro;
  if (!cellOfMacro(m, c)) return -1;
  return corners[c].termToPort[m][p.term];
}
int Sta::pinOfPort(int inst, int port, int c) const {
  int m = db.insts[inst].macro;
  int t = corners[c].portToTerm[m][port];
  return t < 0 ? -1 : db.insts[inst].pins[t];
}
const LibPort* Sta::port(int pin, int c) const {
  int p = portOfPin(pin, c);
  return p < 0 ? nullptr : &cell(db.pins[pin].inst, c)->ports[p];
}
double Sta::pinCap(int pin, int rf, int c) const {
  const Pin& p = db.pins[pin];
  if (p.inst < 0) {
    auto it = sdc.portLoad.find(pin);
    return it == sdc.portLoad.end() ? 0 : it->second;
  }
  const LibPort* lp = port(pin, c);
  if (!lp || lp->dir == PinDir::OUTPUT) return 0;
  return lp->cap[rf];
}
bool Sta::isRegClk(int pin) const {
  const Pin& p = db.pins[pin];
  if (p.inst < 0) return false;
  const LibCell* lc = cell(p.inst);
  if (!lc) return false;
  int q = portOfPin(pin);
  if (q < 0) return false;
  for (int a : lc->arcsFrom[q]) if (lc->arcs[a].type == ArcType::CLKQ_RISE || lc->arcs[a].type == ArcType::CLKQ_FALL || isCheckArc(lc->arcs[a].type)) return true;
  return false;
}

void Sta::invalidate() { full_ = true; reqValid_ = false; graphRev_ = ~0ull; rev_++; }
void Sta::netChanged(int net) {
  par.invalidate(net);
  dirtyNets_.push_back(net);
  reqValid_ = false;
  rev_++;
}

void Sta::instResized(int inst, int) {
  // Pins and nets stay the same. The arc storage may need to grow.
  if (graphRev_ == ~0ull || full_) return;
  graphRev_ = db.netlistRev;
  bindMacros();
  const LibCell* lc = cell(inst);
  if (lc) {
    arcBase_[inst] = (int)corners[0].arcD.size();
    for (auto& c : corners) c.arcD.resize(c.arcD.size() + lc->arcs.size());
  }
  for (int p : db.insts[inst].pins) {
    int n = db.pins[p].net;
    if (n < 0) continue;
    dirtyPins_.push_back(p);
    if (db.isPGNet(n)) continue;
    dirtyNets_.push_back(n);
    if (par.mode == Parasitics::PLACEMENT) par.invalidate(n);  // the pins moved with the new master
  }
  reqValid_ = false;
  rev_++;
}

// ---------------------------------------------------------------- graph

bool Sta::arcEnabled(int inst, const LibCell& lc, const LibArc& a) const {
  if (isCheckArc(a.type) || a.type == ArcType::PRESET || a.type == ArcType::CLEAR || a.type == ArcType::TRI_DISABLE) return false;
  if (lc.isLatch && !lc.isICG && a.type != ArcType::CLKQ_RISE && a.type != ArcType::CLKQ_FALL) return false;
  int f = pinOfPort(inst, a.from), t = pinOfPort(inst, a.to);
  if (f < 0 || t < 0 || db.pins[f].net < 0) return false;
  if (!loopSet_.empty() && loopSet_.count({f, t})) return false;
  if (!sdc.disabledPins.empty() && (sdc.disabledPins.count(f) || sdc.disabledPins.count(t))) return false;
  if (!sdc.disabledArcs.empty() && sdc.disabledArcs.count({f, t})) return false;
  if (!constVal_.empty()) {
    if (constVal_[f] != 2 || constVal_[t] != 2) return false;
    const LibFunc& fn = lc.ports[a.to].func;
    if (!fn.empty() && a.type != ArcType::CLKQ_RISE && a.type != ArcType::CLKQ_FALL) {
      // Blocked by a constant side input?
      bool any = false;
      std::vector<int8_t> v(lc.ports.size(), 2);
      for (size_t q = 0; q < lc.ports.size(); q++) {
        int p = lc.ports[q].dir == PinDir::INPUT ? pinOfPort(inst, (int)q) : -1;
        if (p >= 0 && constVal_[p] != 2) { v[q] = constVal_[p]; any = true; }
      }
      if (any) {
        v[a.from] = 0;
        int x = fn.eval(v);
        v[a.from] = 1;
        int y = fn.eval(v);
        if (x != 2 && x == y) return false;
      }
    }
  }
  return true;
}

void Sta::propagateConstants() {
  constVal_.assign(db.pins.size(), 2);
  std::vector<int> q;
  auto setPin = [&](int p, int v) { if (constVal_[p] == 2) { constVal_[p] = (int8_t)v; q.push_back(p); } };
  for (auto& c : sdc.caseValue) setPin(c.first, c.second);
  for (auto& n : db.nets)
    if (!n.dead && n.use == Use::TIEOFF) {
      int v = n.name.rfind("const1", 0) == 0;
      for (int p : n.pins) if (!db.isDriver(p)) setPin(p, v);
    }
  for (size_t i = 0; i < db.insts.size(); i++) {
    if (db.insts[i].dead) continue;
    const LibCell* lc = cell((int)i);
    if (!lc) continue;
    for (size_t p = 0; p < lc->ports.size(); p++) {
      const LibFunc& f = lc->ports[p].func;
      if (f.nodes.size() == 1 && (f.nodes[0].op == LibFunc::ZERO || f.nodes[0].op == LibFunc::ONE)) {
        int pin = pinOfPort((int)i, (int)p);
        if (pin >= 0) setPin(pin, f.nodes[0].op == LibFunc::ONE);
      }
    }
  }
  for (size_t k = 0; k < q.size(); k++) {
    int p = q[k];
    const Pin& P = db.pins[p];
    if (db.isDriver(p)) {
      if (P.net >= 0) for (int w : db.nets[P.net].pins) if (w != p && !db.isDriver(w)) setPin(w, constVal_[p]);
      continue;
    }
    if (P.inst < 0) continue;
    const LibCell* lc = cell(P.inst);
    if (!lc || lc->isSeq() || lc->isICG) continue;
    std::vector<int8_t> v(lc->ports.size(), 2);
    for (size_t j = 0; j < lc->ports.size(); j++) { int x = pinOfPort(P.inst, (int)j); if (x >= 0) v[j] = constVal_[x]; }
    for (size_t j = 0; j < lc->ports.size(); j++) {
      if (lc->ports[j].dir != PinDir::OUTPUT || lc->ports[j].func.empty()) continue;
      int r = lc->ports[j].func.eval(v);
      int x = pinOfPort(P.inst, (int)j);
      if (r != 2 && x >= 0) setPin(x, r);
    }
  }
}

void Sta::refreshOrder() {
  if (!orderDirty_) return;
  orderDirty_ = false;
  size_t N = level_.size();
  maxLevel_ = 0;
  for (size_t p = 0; p < N; p++) maxLevel_ = std::max(maxLevel_, level_[p]);
  levelStart_.assign(maxLevel_ + 2, 0);
  for (size_t p = 0; p < N; p++) if (level_[p] >= 0) levelStart_[level_[p] + 1]++;
  for (int l = 0; l <= maxLevel_; l++) levelStart_[l + 1] += levelStart_[l];
  order_.assign(levelStart_[maxLevel_ + 1], 0);
  std::vector<int> pos(levelStart_.begin(), levelStart_.end());
  for (size_t p = 0; p < N; p++) if (level_[p] >= 0) order_[pos[level_[p]]++] = (int)p;
}

void Sta::netlistEdited(const std::vector<int>& nets, const std::vector<int>& insts) {
  if (graphRev_ == ~0ull || full_) return;  // the next update starts from scratch anyway
  bindMacros();
  size_t N = db.pins.size();
  if (level_.size() < N) {
    level_.resize(N, -1);
    isEnd_.resize(N, 0); isSrc_.resize(N, 0); thruFlag_.resize(N, 0);
    constVal_.resize(N, 2);
    epSlack_.resize(N, {kUnset, kUnset});
    epCorner_.resize(N, {0, 0});
    std::array<std::array<float, 2>, 2> z{};
    for (auto& c : corners) {
      c.slew.resize(N, z); c.wireDelay.resize(N, z); c.arr.resize(N); c.elmore.resize(N, {0, 0}); c.idealClk.resize(N, 0);
    }
  }
  for (auto& c : corners) if (c.net.size() < db.nets.size()) c.net.resize(db.nets.size());
  arcBase_.resize(db.insts.size(), 0);
  for (int i : insts) {
    const LibCell* lc = db.insts[i].dead ? nullptr : cell(i);
    if (lc) {
      arcBase_[i] = (int)corners[0].arcD.size();
      for (auto& c : corners) c.arcD.resize(c.arcD.size() + lc->arcs.size());
    }
    for (int p : db.insts[i].pins) {
      if (!lc) { level_[p] = -1; for (auto& c : corners) { c.arr[p].clear(); if ((size_t)p < c.req.size()) { c.req[p].clear(); c.slack[p] = {kUnset, kUnset}; } } } else dirtyPins_.push_back(p);
    }
  }
  // Raise levels behind the edit; they never need to go down.
  std::vector<int> wl;
  auto raise = [&](int p, int l) { if (level_[p] < l) { level_[p] = l; maxLevel_ = std::max(maxLevel_, l); wl.push_back(p); } };
  for (int i : insts) if (!db.insts[i].dead) for (int p : db.insts[i].pins) raise(p, 0);
  for (int n : nets) {
    if (db.nets[n].dead) continue;
    par.invalidate(n);
    dirtyNets_.push_back(n);
    for (int p : db.nets[n].pins) if (db.isDriver(p)) wl.push_back(p);
  }
  while (!wl.empty()) {
    int p = wl.back();
    wl.pop_back();
    const Pin& P = db.pins[p];
    if (db.isDriver(p)) {
      if (P.net >= 0 && !db.isPGNet(P.net)) for (int w : db.nets[P.net].pins) if (!db.isDriver(w)) raise(w, level_[p] + 1);
    } else if (P.inst >= 0) {
      const LibCell* lc = cell(P.inst);
      int pt = lc ? portOfPin(p) : -1;
      if (pt >= 0) for (int ai : lc->arcsFrom[pt]) if (arcEnabled(P.inst, *lc, lc->arcs[ai])) raise(pinOfPort(P.inst, lc->arcs[ai].to), level_[p] + 1);
    }
    auto ref = refIn_.find(p);
    if (ref != refIn_.end()) for (int q : ref->second) raise(q, level_[p] + 1);
  }
  orderDirty_ = true;
  graphRev_ = db.netlistRev;
  reqValid_ = false;
  rev_++;
}

void Sta::buildGraph() {
  bindMacros();
  size_t N = db.pins.size();
  propagateConstants();
  loopSet_.clear();
  arcBase_.assign(db.insts.size(), 0);
  int na = 0;
  for (size_t i = 0; i < db.insts.size(); i++) {
    arcBase_[i] = na;
    if (db.insts[i].dead) continue;
    if (const LibCell* lc = cell((int)i)) na += (int)lc->arcs.size();
  }
  level_.assign(N, -1);
  isEnd_.assign(N, 0);
  isSrc_.assign(N, 0);
  thruFlag_.assign(N, 0);
  clkAtPin_.clear(); inDelAtPin_.clear(); outDelAtPin_.clear();
  for (size_t k = 0; k < sdc.clocks.size(); k++)
    if (!sdc.clocks[k].dead) for (int p : sdc.clocks[k].pins) { clkAtPin_[p].push_back((int)k); isSrc_[p] = 1; }
  for (size_t k = 0; k < sdc.inDelays.size(); k++) { inDelAtPin_[sdc.inDelays[k].pin].push_back((int)k); isSrc_[sdc.inDelays[k].pin] = 1; }
  for (size_t k = 0; k < sdc.outDelays.size(); k++) outDelAtPin_[sdc.outDelays[k].pin].push_back((int)k);
  refIn_.clear(); refOut_.clear();
  for (auto& d : sdc.inDelays) if (d.refPin >= 0 && !clkAtPin_.count(d.pin)) refIn_[d.refPin].push_back(d.pin);
  for (auto& d : sdc.outDelays) if (d.refPin >= 0) refOut_[d.refPin].push_back(d.pin);
  bool maxDelay = false;
  excEdges_ = false;
  for (auto& e : sdc.exceptions) {
    for (auto& t : e.thru) for (int p : t.pins) thruFlag_[p] = 1;
    maxDelay |= e.type == PathException::MAX_DELAY || e.type == PathException::MIN_DELAY;
    excEdges_ |= e.edges();
  }
  launchExcCache_.clear();
  relCache_.clear();
  useCrpr_ = sdc.hasDerate();

  // Kahn's algorithm; loops are cut at the first unresolved cell output.
  std::vector<int> indeg(N, 0);
  std::vector<std::vector<int>> instOut;  // enabled arcs, rebuilt per use to save memory
  auto live = [&](int p) { const Pin& P = db.pins[p]; return P.inst < 0 ? !db.ports[P.term].dead : !db.insts[P.inst].dead; };
  for (size_t p = 0; p < N; p++) {
    if (!live((int)p)) continue;
    level_[p] = 0;
  }
  for (size_t n = 0; n < db.nets.size(); n++) {
    const Net& nt = db.nets[n];
    if (nt.dead || isPG(nt.use)) continue;
    int nd = 0;
    for (int p : nt.pins) nd += db.isDriver(p);
    if (nd) for (int p : nt.pins) if (!db.isDriver(p)) indeg[p] += nd;
  }
  for (size_t i = 0; i < db.insts.size(); i++) {
    if (db.insts[i].dead) continue;
    const LibCell* lc = cell((int)i);
    if (!lc) continue;
    for (auto& a : lc->arcs) if (arcEnabled((int)i, *lc, a)) indeg[pinOfPort((int)i, a.to)]++;
  }
  for (auto& r : refIn_) for (int p : r.second) indeg[p]++;  // a port waits for its reference pin
  std::vector<int> q;
  q.reserve(N);
  std::vector<char> done(N, 0);
  for (size_t p = 0; p < N; p++) if (level_[p] == 0 && indeg[p] == 0) { q.push_back((int)p); done[p] = 1; }
  size_t head = 0, scan = 0;
  auto relax = [&](int u, int v) {
    level_[v] = std::max(level_[v], level_[u] + 1);
    if (--indeg[v] == 0 && !done[v]) { q.push_back(v); done[v] = 1; }
  };
  int nLive = 0;
  for (size_t p = 0; p < N; p++) nLive += level_[p] >= 0;
  int loops = 0;
  for (;;) {
    while (head < q.size()) {
      int u = q[head++];
      const Pin& P = db.pins[u];
      if (db.isDriver(u)) {
        if (P.net >= 0 && !db.isPGNet(P.net)) for (int w : db.nets[P.net].pins) if (!db.isDriver(w)) relax(u, w);
      } else if (P.inst >= 0) {
        const LibCell* lc = cell(P.inst);
        if (!lc) continue;
        int pt = portOfPin(u);
        if (pt < 0) continue;
        for (int ai : lc->arcsFrom[pt]) if (arcEnabled(P.inst, *lc, lc->arcs[ai])) relax(u, pinOfPort(P.inst, lc->arcs[ai].to));
      }
      if (!refIn_.empty()) { auto r = refIn_.find(u); if (r != refIn_.end()) for (int p : r->second) relax(u, p); }
    }
    if ((int)q.size() >= nLive) break;
    // Combinational loop: from a pin that still waits go back until a cell output comes up again.
    int pick = -1;
    for (; scan < N; scan++) if (level_[scan] >= 0 && !done[scan] && db.isDriver((int)scan) && db.pins[scan].inst >= 0) { pick = (int)scan; break; }
    if (pick < 0) break;
    std::unordered_set<int> seen;
    for (int x = pick; x >= 0;) {
      const Pin& X = db.pins[x];
      if (db.isDriver(x) && X.inst >= 0) { pick = x; if (!seen.insert(x).second) break; }
      int from = -1;
      if (!db.isDriver(x)) { for (int d : db.nets[X.net].pins) if (db.isDriver(d) && !done[d]) { from = d; break; } }
      else if (X.inst < 0) { for (auto& d : sdc.inDelays) if (d.pin == x && d.refPin >= 0 && !done[d.refPin]) { from = d.refPin; break; } }
      else {
        const LibCell* lc = cell(X.inst);
        for (int ai : lc->arcsTo[portOfPin(x)]) if (arcEnabled(X.inst, *lc, lc->arcs[ai]) && !done[pinOfPort(X.inst, lc->arcs[ai].from)]) { from = pinOfPort(X.inst, lc->arcs[ai].from); break; }
      }
      x = from;
    }
    int inst = db.pins[pick].inst;
    const LibCell* lc = cell(inst);
    int pt = portOfPin(pick);
    for (int ai : lc->arcsTo[pt]) {
      if (!arcEnabled(inst, *lc, lc->arcs[ai])) continue;
      int f = pinOfPort(inst, lc->arcs[ai].from);
      if (!done[f]) loopSet_.insert({f, pick});
    }
    loops++;
    done[pick] = 1;
    indeg[pick] = 0;
    q.push_back(pick);
  }
  if (loops) warn("STA", 3, "%d combinational loop(s) were cut", loops);
  orderDirty_ = true;
  refreshOrder();

  // Endpoints.
  endpoints_.clear();
  for (size_t i = 0; i < db.insts.size(); i++) {
    if (db.insts[i].dead) continue;
    const LibCell* lc = cell((int)i);
    if (!lc) continue;
    for (auto& a : lc->arcs) {
      if (!isSetupLike(a.type) && !isHoldLike(a.type)) continue;
      int p = pinOfPort((int)i, a.to);
      if (p >= 0 && db.pins[p].net >= 0 && !isEnd_[p] && constVal_[p] == 2) { isEnd_[p] = 1; endpoints_.push_back(p); }
    }
  }
  for (auto& P : db.ports) {
    if (P.dead || isPG(P.use)) continue;
    if (outDelAtPin_.count(P.pin) || (maxDelay && P.dir != PinDir::INPUT)) { isEnd_[P.pin] = 1; endpoints_.push_back(P.pin); }
  }
  epSlack_.assign(N, {kUnset, kUnset});
  epCorner_.assign(N, {0, 0});
  for (auto& c : corners) {
    std::array<std::array<float, 2>, 2> z{};
    c.slew.assign(N, z);
    c.wireDelay.assign(N, z);
    c.arr.assign(N, {});
    c.req.clear();
    c.slack.clear();
    c.elmore.assign(N, {0, 0});
    c.net.assign(db.nets.size(), {});
    c.arcD.assign(na, {});
    c.idealClk.assign(N, 0);
  }
  tags_.clear();
  tagIdx_.clear();
  graphRev_ = db.netlistRev;
  dirtyNets_.clear();
  dirtyPins_.clear();
  full_ = true;
}

// ---------------------------------------------------------------- tags

int Sta::internTag(const Tag& t) {
  std::lock_guard<std::mutex> lk(*tagMu_);
  auto it = tagIdx_.find(t);
  if (it != tagIdx_.end()) return it->second;
  if (tags_.empty()) tags_.reserve(1 << 16);
  int id = (int)tags_.size();
  if (tags_.size() == tags_.capacity()) fail("STA", 9, "too many path tags");
  tags_.push_back(t);
  tagIdx_[t] = id;
  return id;
}

int Sta::launchExc(int pin, int rf) {
  std::lock_guard<std::mutex> lk(*tagMu_);
  auto it = launchExcCache_.find(2 * pin + rf);
  if (it != launchExcCache_.end()) return it->second;
  std::vector<std::pair<int, int>> st;
  for (size_t k = 0; k < sdc.exceptions.size(); k++)
    if (sdc.exceptions[k].from.pins.count(pin) && (sdc.exceptions[k].fromRf < 0 || sdc.exceptions[k].fromRf == rf)) st.emplace_back((int)k, 0);
  auto e = excIdx_.find(st);
  int id;
  if (e != excIdx_.end()) id = e->second;
  else { id = (int)excStates_.size(); excStates_.push_back(st); excIdx_[st] = id; }
  launchExcCache_[2 * pin + rf] = id;
  return id;
}

int Sta::advanceExc(const Tag& t, int pin, int rf) {
  std::lock_guard<std::mutex> lk(*tagMu_);
  std::vector<std::pair<int, int>> st = excStates_[t.exc];
  bool ch = false;
  for (size_t k = 0; k < sdc.exceptions.size(); k++) {
    const PathException& e = sdc.exceptions[k];
    if (e.thru.empty()) continue;
    int si = -1;
    for (size_t j = 0; j < st.size(); j++) if (st[j].first == (int)k) si = (int)j;
    if (si < 0) {
      if (!e.from.pins.empty() && e.from.clocks.empty()) continue;
      if (!e.from.clocks.empty() && (t.clkEdge < 0 || !e.from.clocks.count(t.clkEdge / 2) || (e.fromRf >= 0 && t.clkEdge % 2 != e.fromRf))) continue;
    }
    int stage = si < 0 ? 0 : st[si].second;
    if (stage < (int)e.thru.size() && e.thru[stage].pins.count(pin) && (e.thru[stage].rf < 0 || e.thru[stage].rf == rf)) {
      if (si < 0) st.emplace_back((int)k, stage + 1); else st[si].second++;
      ch = true;
    }
  }
  if (!ch) return t.exc;
  std::sort(st.begin(), st.end());
  auto it = excIdx_.find(st);
  if (it != excIdx_.end()) return it->second;
  int id = (int)excStates_.size();
  excStates_.push_back(st);
  excIdx_[st] = id;
  return id;
}

int Sta::wireTag(int tag, int pin, int rf) {
  if (!thruFlag_[pin] || tags_[tag].isClk) return tag;
  Tag t = tags_[tag];
  int e = advanceExc(t, pin, rf);
  if (e == t.exc) return tag;
  t.exc = e;
  return internTag(t);
}

int Sta::transitTag(int tag, const LibArc& a, int fromPin, int toPin, int rfIn, int rfOut) {
  const Tag& t = tags_[tag];
  if (a.type == ArcType::CLKQ_RISE || a.type == ArcType::CLKQ_FALL) {
    if (!t.isClk) return -1;
    Tag n;
    n.clkEdge = t.clkEdge;
    n.exc = sdc.exceptions.empty() ? 0 : launchExc(fromPin, rfIn);
    if (useCrpr_ && !clockIdeal(t.clkEdge)) { int net = db.pins[fromPin].net; n.crpr = net >= 0 ? db.netDriver(net) : -1; }
    if (thruFlag_[toPin]) n.exc = advanceExc(n, toPin, rfOut);
    return internTag(n);
  }
  return wireTag(tag, toPin, rfOut);
}

std::string Sta::tagName(int id) const {
  const Tag& t = tags_[id];
  if (t.clkEdge < 0) return "(none)";
  return sdc.clocks[t.clkEdge / 2].name + (t.clkEdge % 2 ? " (fall)" : " (rise)") + (t.isClk ? " clk" : "");
}

static inline void mergeArr(ArrVec& v, int tag, int mm, int rf, float t) {
  for (auto& a : v)
    if (a.tag == tag) {
      a.t[mm][rf] = mm == MAX ? std::max(a.t[mm][rf], t) : std::min(a.t[mm][rf], t);
      return;
    }
  Arr a;
  a.tag = tag;
  a.t[MIN][0] = a.t[MIN][1] = kUnset;
  a.t[MAX][0] = a.t[MAX][1] = -kUnset;
  a.t[mm][rf] = t;
  v.push_back(a);
}

// ---------------------------------------------------------------- delay calculation

double Sta::slewSpan(int c) const {
  const Library& L = *corners[c].libs[0];
  return L.slewDerate / (L.slewHi[RISE] - L.slewLo[RISE]);
}

// A saturated ramp of duration T through one pole with time constant tau.
void Sta::wireRamp(double tau, double slew, double span, double& delay, double& slewOut) {
  if (tau <= 0) { delay = 0; slewOut = slew; return; }
  if (tau < slew * 1e-3) { delay = tau; slewOut = slew; return; }
  double T = slew * span;
  double lo = 0.5 - 0.5 / span, hi = 0.5 + 0.5 / span;  // thresholds symmetric around 50%
  if (T < 1e-9) {
    delay = tau * M_LN2;
    slewOut = tau * std::log((1 - lo) / (1 - hi));
    return;
  }
  double eT = std::exp(-T / tau);
  double vT = (T - tau * (1 - eT)) / T;
  auto cross = [&](double L) {
    if (vT >= L) {
      double t = std::min(L * T + tau, T);
      for (int i = 0; i < 20; i++) {
        double e = std::exp(-t / tau);
        double f = t - tau * (1 - e) - L * T;
        double g = 1 - e;
        if (g < 1e-12) break;
        double nt = t - f / g;
        if (std::fabs(nt - t) < 1e-9 * T + 1e-12) { t = nt; break; }
        t = nt;
      }
      return t;
    }
    return T + tau * std::log((tau / T) * (1 - eT) / (1 - L));
  };
  delay = cross(0.5) - 0.5 * T;
  slewOut = cross(hi) - cross(lo);
  if (slewOut < slew) slewOut = slew;
}

void Sta::computeNet(int ci, int net) {
  Corner& C = corners[ci];
  Corner::NetCalc& nc = C.net[net];
  const Net& N = db.nets[net];
  const RcTree& t = par.tree(net);
  double pc[2] = {0, 0};
  size_t np = N.pins.size();
  if (t.empty()) {
    for (int p : N.pins) for (int rf = 0; rf < 2; rf++) pc[rf] += pinCap(p, rf, ci);
    for (int rf = 0; rf < 2; rf++) { nc.c[rf] = nc.c1[rf] = (float)pc[rf]; nc.c2[rf] = nc.r[rf] = 0; }
    for (int p : N.pins) C.elmore[p] = {0, 0};
    nc.valid = true;
    return;
  }
  size_t n = t.parent.size();
  static thread_local std::vector<double> cap, cd, el, cs, m2;
  for (int rf = 0; rf < 2; rf++) {
    cap.assign(t.c.begin(), t.c.end());
    for (size_t i = 0; i < np; i++) cap[t.pinNode[i]] += pinCap(N.pins[i], rf, ci);
    cd = cap;
    for (size_t i = n; i-- > 1;) cd[t.parent[i]] += cd[i];
    el.assign(n, 0);
    for (size_t i = 1; i < n; i++) el[i] = el[t.parent[i]] + t.r[i] * cd[i];
    cs.resize(n);
    for (size_t i = 0; i < n; i++) cs[i] = cap[i] * el[i];
    double y2 = 0;
    for (size_t i = 0; i < n; i++) y2 -= cs[i];
    for (size_t i = n; i-- > 1;) cs[t.parent[i]] += cs[i];
    m2.assign(n, 0);
    double y3 = 0;
    for (size_t i = 1; i < n; i++) m2[i] = m2[t.parent[i]] + t.r[i] * cs[i];
    for (size_t i = 0; i < n; i++) y3 += cap[i] * m2[i];
    double y1 = cd[0];
    nc.c[rf] = (float)y1;
    if (y3 > 0 && y2 < 0) {
      double c2 = y2 * y2 / y3;
      if (c2 > y1) c2 = y1;
      nc.c2[rf] = (float)c2;
      nc.c1[rf] = (float)(y1 - c2);
      nc.r[rf] = (float)(-y3 * y3 / (y2 * y2 * y2));
    } else { nc.c1[rf] = (float)y1; nc.c2[rf] = nc.r[rf] = 0; }
    for (size_t i = 0; i < np; i++) C.elmore[N.pins[i]][rf] = (float)el[t.pinNode[i]];
  }
  nc.valid = true;
}

void Sta::gateDelay(const LibCell&, const LibArc& a, int rfOut, double inSlew, double load, double& delay, double& slew) const {
  delay = a.delay[rfOut].eval(inSlew, load);
  slew = a.slew[rfOut].empty() ? 0 : a.slew[rfOut].eval(inSlew, load);
  if (slew < 0) slew = 0;
}

// Effective capacitance of a pi load seen by a ramp with 0-100% duration T.
static double ceffOf(double c1, double r, double c2, double T) {
  double tau = r * c2, tx = 0.5 * T;
  if (tau <= 1e-3 * tx || c2 <= 0) return c1 + c2;
  double x = tx / tau;
  return c1 + c2 * (1 - (1 - std::exp(-x)) / x);
}

void Sta::gateDelay(const LibCell& lc, const LibArc& a, int rfOut, double inSlew, const PiLoad& w, double span, double& delay, double& slew) const {
  double load = w.c;
  if (w.r * w.c2 > 0)
    for (int it = 0; it < 3; it++) {
      gateDelay(lc, a, rfOut, inSlew, load, delay, slew);
      const double next = ceffOf(w.c1, w.r, w.c2, std::max(slew * span, 1e-6));
      const bool settled = std::fabs(next - load) < 1e-3 * load;
      load = next;
      if (settled) break;
    }
  gateDelay(lc, a, rfOut, inSlew, load, delay, slew);
}

double Sta::cellDelay(const LibCell& c, int outPort, double inSlew, double load, double* outSlew, int fromPort) const {
  double d = 0, s = 0;
  for (int ai : c.arcsTo[outPort]) {
    const LibArc& a = c.arcs[ai];
    if (isCheckArc(a.type) || a.type == ArcType::PRESET || a.type == ArcType::CLEAR) continue;
    if (fromPort >= 0 && a.from != fromPort) continue;
    for (int rf = 0; rf < 2; rf++) {
      if (a.delay[rf].empty()) continue;
      double dd, ss;
      gateDelay(c, a, rf, inSlew, load, dd, ss);
      d = std::max(d, dd);
      s = std::max(s, ss);
    }
  }
  if (outSlew) *outSlew = s;
  return d;
}

void Sta::outEdges(const LibArc& a, int rfIn, bool out[2]) {
  out[0] = out[1] = false;
  switch (a.type) {
    case ArcType::CLKQ_RISE: if (rfIn == RISE) out[0] = out[1] = true; return;
    case ArcType::CLKQ_FALL: if (rfIn == FALL) out[0] = out[1] = true; return;
    case ArcType::COMB_RISE: if (a.sense == Sense::NON || (a.sense == Sense::POS) == (rfIn == RISE)) out[RISE] = true; return;
    case ArcType::COMB_FALL: if (a.sense == Sense::NON || (a.sense == Sense::POS) == (rfIn == FALL)) out[FALL] = true; return;
    default: break;
  }
  if (a.sense == Sense::POS) out[rfIn] = true;
  else if (a.sense == Sense::NEG) out[1 - rfIn] = true;
  else out[0] = out[1] = true;
}

double Sta::clkLatency(int clkEdge, int mm) const {
  const Clock& k = sdc.clocks[clkEdge / 2];
  int rf = clkEdge % 2;
  return k.srcLatency[mm][rf] + (k.propagated ? 0 : k.latency[mm][rf]);
}

std::vector<int> Sta::ioEdges(const IoDelay& d, int ci) const {
  std::vector<int> v;
  if (d.refPin >= 0) {
    int rf = d.clockFall ? FALL : RISE;
    for (auto& x : corners[ci].arr[d.refPin]) {
      const Tag& t = tags_[x.tag];
      if (t.isClk && (d.clock < 0 || t.clkEdge / 2 == d.clock) && (x.has(MIN, rf) || x.has(MAX, rf))) v.push_back(t.clkEdge);
    }
  }
  if (v.empty() && d.clock >= 0) v.push_back(d.clock * 2 + (d.clockFall ? 1 : 0));
  return v;
}

double Sta::ioLatency(const IoDelay& d, int clkEdge, int ci, int mm, int* refTag) const {
  const Clock& k = sdc.clocks[clkEdge / 2];
  int e = clkEdge % 2, rf = d.clockFall ? FALL : RISE;
  if (d.refPin < 0) return (d.noSource ? 0 : k.srcLatency[mm][e]) + (k.propagated || d.noNetwork ? 0 : k.latency[mm][e]);
  if (k.propagated)
    for (auto& x : corners[ci].arr[d.refPin])
      if (tags_[x.tag].isClk && tags_[x.tag].clkEdge == clkEdge && x.has(mm, rf)) { if (refTag) *refTag = x.tag; return x.t[mm][rf] - k.wave[e]; }
  return k.srcLatency[mm][e];
}

// Reference pins without a clock are a mistake in the constraints.
void Sta::checkReferences() {
  for (auto* m : {&refIn_, &refOut_}) for (auto& r : *m) {
    bool clk = false;
    for (auto& x : corners[0].arr[r.first]) clk |= tags_[x.tag].isClk;
    if (!clk) warn("STA", 14, "no clock reaches the reference pin %s, the external delays count from the clock source", db.pinName(r.first).c_str());
  }
}

// Slew at an input port and delay of the cell or resistor behind it. Of the cell only the part of the
// delay that the load causes counts.
void Sta::portDriver(int ci, int pin, double slew[2], double delay[2]) {
  Corner& C = corners[ci];
  slew[RISE] = slew[FALL] = delay[RISE] = delay[FALL] = 0;
  const int net = db.pins[pin].net;
  auto pd = sdc.portDrive.find(pin);
  const LibCell* lc = pd == sdc.portDrive.end() || net < 0 ? nullptr : C.find(pd->second.cell);
  if (lc) {
    int op = pd->second.toPort.empty() ? -1 : lc->findPort(pd->second.toPort);
    if (op < 0) for (size_t j = 0; j < lc->ports.size(); j++) if (lc->ports[j].dir == PinDir::OUTPUT) { op = (int)j; break; }
    int fp = pd->second.fromPort.empty() ? -1 : lc->findPort(pd->second.fromPort);
    if (op >= 0) for (int ai : lc->arcsTo[op]) {
      const LibArc& a = lc->arcs[ai];
      if (isCheckArc(a.type) || (fp >= 0 && a.from != fp)) continue;
      for (int rf = 0; rf < 2; rf++) {
        if (a.delay[rf].empty()) continue;
        double d1, s1, d0, s0;
        gateDelay(*lc, a, rf, pd->second.inSlew[rf], C.net[net].c[rf], d1, s1);
        gateDelay(*lc, a, rf, pd->second.inSlew[rf], 0, d0, s0);
        delay[rf] = std::max(delay[rf], d1 - d0);
        slew[rf] = std::max(slew[rf], s1);
      }
    }
  }
  auto pr = sdc.portRes.find(pin);
  if (pr != sdc.portRes.end() && net >= 0)
    for (int rf = 0; rf < 2; rf++) { double rc = pr->second * C.net[net].c[rf]; delay[rf] += rc * M_LN2; slew[rf] = std::max(slew[rf], rc * 2.2 / slewSpan(ci)); }
}

void Sta::computeSource(int ci, int pin) {
  Corner& C = corners[ci];
  double sl[2] = {0, 0}, dd[2] = {0, 0};
  if (db.pins[pin].inst < 0) {
    portDriver(ci, pin, sl, dd);
    auto ps = sdc.portSlew.find(pin);
    for (int mm = 0; mm < 2; mm++) for (int rf = 0; rf < 2; rf++) C.slew[pin][mm][rf] = (float)std::max(sl[rf], ps == sdc.portSlew.end() ? 0 : ps->second[mm][rf]);
  }
  auto ck = clkAtPin_.find(pin);
  if (ck != clkAtPin_.end()) {
    ArrVec old = std::move(C.arr[pin]);
    C.arr[pin].clear();
    bool ideal = true;
    for (int k : ck->second) {
      const Clock& K = sdc.clocks[k];
      ideal &= !K.propagated;
      double extra[2] = {0, 0};
      if (K.generated && K.propagated && K.master >= 0) {
        // Source latency from the master clock path that reaches this pin.
        extra[MIN] = kUnset; extra[MAX] = -kUnset;
        for (auto& a : old) {
          const Tag& t = tags_[a.tag];
          if (t.clkEdge / 2 != K.master || t.clkEdge < 0) continue;
          for (int mm = 0; mm < 2; mm++)
            for (int rf = 0; rf < 2; rf++)
              if (a.has(mm, rf)) {
                double v = a.t[mm][rf] - sdc.clocks[K.master].wave[t.clkEdge % 2];
                extra[mm] = mm == MAX ? std::max(extra[mm], v) : std::min(extra[mm], v);
              }
        }
        if (extra[MIN] > kUnset / 2) extra[MIN] = 0;
        if (extra[MAX] < -kUnset / 2) extra[MAX] = 0;
      }
      for (int rf = 0; rf < 2; rf++) {
        Tag t;
        t.clkEdge = k * 2 + rf;
        t.isClk = true;
        int id = internTag(t);
        for (int mm = 0; mm < 2; mm++) mergeArr(C.arr[pin], id, mm, rf, (float)(K.wave[rf] + clkLatency(t.clkEdge, mm) + extra[mm] + (K.propagated ? dd[rf] : 0)));
      }
    }
    C.idealClk[pin] = ideal;
    return;
  }
  // Input port.
  C.arr[pin].clear();
  C.idealClk[pin] = 0;
  auto launch = [&](int edge, int rf) {
    Tag t;
    t.clkEdge = edge;
    t.exc = sdc.exceptions.empty() ? 0 : launchExc(pin, rf);
    if (thruFlag_[pin]) t.exc = advanceExc(t, pin, rf);
    return internTag(t);
  };
  auto id = inDelAtPin_.find(pin);
  if (id != inDelAtPin_.end()) {
    for (int k : id->second) {
      const IoDelay& D = sdc.inDelays[k];
      std::vector<int> edges = ioEdges(D, ci);
      if (edges.empty()) edges.push_back(-1);  // no clock, for set_max_delay
      for (int edge : edges)
        for (int rf = 0; rf < 2; rf++) {
          int ti = launch(edge, rf);
          for (int mm = 0; mm < 2; mm++) {
            if (!D.has[mm]) continue;
            double base = edge >= 0 ? sdc.clocks[edge / 2].wave[edge % 2] + ioLatency(D, edge, ci, mm) : 0;
            mergeArr(C.arr[pin], ti, mm, rf, (float)(base + D.v[mm][rf] + dd[rf]));
          }
        }
    }
  } else {
    bool md = false;
    for (auto& e : sdc.exceptions) md |= e.type == PathException::MAX_DELAY || e.type == PathException::MIN_DELAY;
    if (md) for (int rf = 0; rf < 2; rf++) { int ti = launch(-1, rf); for (int mm = 0; mm < 2; mm++) mergeArr(C.arr[pin], ti, mm, rf, (float)dd[rf]); }
  }
}

void Sta::computeDriver(int ci, int pin) {
  Corner& C = corners[ci];
  const Pin& P = db.pins[pin];
  C.arr[pin].clear();
  C.idealClk[pin] = 0;
  auto& S = C.slew[pin];
  S[MIN][0] = S[MIN][1] = kUnset;
  S[MAX][0] = S[MAX][1] = -1;
  const LibCell* lc = cell(P.inst, ci);
  int pt = lc ? portOfPin(pin, ci) : -1;
  if (pt < 0 || constVal_[pin] != 2) {
    for (auto& a : S) a[0] = a[1] = 0;
    return;
  }
  const Corner::NetCalc* nc = P.net >= 0 ? &C.net[P.net] : nullptr;
  double span = slewSpan(ci);
  bool ideal = false, anyClk = false;
  for (int ai : lc->arcsTo[pt]) {
    const LibArc& a = lc->arcs[ai];
    if (!arcEnabled(P.inst, *lc, a)) continue;
    int u = pinOfPort(P.inst, a.from, ci);
    Corner::ArcD& ad = C.arcD[arcBase_[P.inst] + ai];
    bool uIdeal = C.idealClk[u];
    const Clock* ick = nullptr;
    if (uIdeal) for (auto& x : C.arr[u]) if (tags_[x.tag].isClk) { ick = &sdc.clocks[tags_[x.tag].clkEdge / 2]; break; }
    for (int ri = 0; ri < 2; ri++) {
      bool oe[2];
      outEdges(a, ri, oe);
      for (int ro = 0; ro < 2; ro++) {
        if (!oe[ro] || a.delay[ro].empty()) continue;
        double lastS = -1, lastD = 0, lastO = 0;
        for (int mm = 0; mm < 2; mm++) {
          double s = uIdeal ? (ick ? ick->slew[mm][ri] : 0) : C.slew[u][mm][ri];
          if (s != lastS) {
            gateDelay(*lc, a, ro, s, nc ? PiLoad{nc->c[ro], nc->c1[ro], nc->r[ro], nc->c2[ro]} : PiLoad(), span, lastD, lastO);
            lastS = s;
          }
          ad.d[mm][ri][ro] = (float)lastD;
          S[mm][ro] = mm == MAX ? std::max(S[mm][ro], (float)lastO) : std::min(S[mm][ro], (float)lastO);
        }
        for (auto& x : C.arr[u]) {
          if (!x.has(MIN, ri) && !x.has(MAX, ri)) continue;
          int nt = transitTag(x.tag, a, u, pin, ri, ro);
          if (nt < 0) continue;
          bool clk = tags_[x.tag].isClk;
          bool id = clk && clockIdeal(tags_[x.tag].clkEdge) && tags_[nt].isClk;
          if (tags_[nt].isClk) { anyClk = true; ideal = id; }
          for (int mm = 0; mm < 2; mm++)
            if (x.has(mm, ri)) mergeArr(C.arr[pin], nt, mm, ro, x.t[mm][ri] + (id ? 0.f : (float)(ad.d[mm][ri][ro] * sdc.derate[mm][0][clk ? 1 : 0])));
        }
      }
    }
  }
  for (int rf = 0; rf < 2; rf++) {
    if (S[MAX][rf] < 0) S[MAX][rf] = 0;
    if (S[MIN][rf] > kUnset / 2) S[MIN][rf] = S[MAX][rf];
  }
  C.idealClk[pin] = anyClk && ideal;
  if (isSrc_[pin]) {
    auto sv = C.slew[pin];
    computeSource(ci, pin);
    C.slew[pin] = sv;
  }
  if (!sdc.stopClk.empty()) endClocks(C.arr[pin], pin);
}

// Removes clocks that set_clock_sense -stop_propagation ends at a pin.
void Sta::endClocks(ArrVec& v, int pin) const {
  auto it = sdc.stopClk.find(pin);
  if (it == sdc.stopClk.end()) return;
  size_t w = 0;
  for (size_t i = 0; i < v.size(); i++) {
    const Tag& t = tags_[v[i].tag];
    if (t.isClk && (it->second.empty() || it->second.count(t.clkEdge / 2))) continue;
    if (w != i) v[w] = v[i];
    w++;
  }
  v.resize(w);
}

void Sta::computePin(int ci, int pin) {
  Corner& C = corners[ci];
  const Pin& P = db.pins[pin];
  if (db.isDriver(pin)) {
    if (P.net >= 0 && !C.net[P.net].valid) computeNet(ci, P.net);
    if (P.inst < 0) {
      if (isSrc_[pin] || !sdc.exceptions.empty()) computeSource(ci, pin);
      else {
        C.arr[pin].clear();
        computeSource(ci, pin);
      }
    } else computeDriver(ci, pin);
    return;
  }
  // Load pin.
  C.arr[pin].clear();
  C.idealClk[pin] = 0;
  auto& S = C.slew[pin];
  auto& W = C.wireDelay[pin];
  if (P.net < 0 || db.isPGNet(P.net) || constVal_[pin] != 2) { S = {}; W = {}; return; }
  double span = slewSpan(ci);
  bool first = true;
  for (int d : db.nets[P.net].pins) {
    if (!db.isDriver(d)) continue;
    for (int rf = 0; rf < 2; rf++) {
      double el = C.elmore[pin][rf];
      for (int mm = 0; mm < 2; mm++) {
        double dl, so;
        if (mm == MAX && C.slew[d][MAX][rf] == C.slew[d][MIN][rf] && first) { W[MAX][rf] = W[MIN][rf]; S[MAX][rf] = S[MIN][rf]; continue; }
        wireRamp(el, C.slew[d][mm][rf], span, dl, so);
        if (first) { W[mm][rf] = (float)dl; S[mm][rf] = (float)so; }
        else {
          W[mm][rf] = mm == MAX ? std::max(W[mm][rf], (float)dl) : std::min(W[mm][rf], (float)dl);
          S[mm][rf] = mm == MAX ? std::max(S[mm][rf], (float)so) : std::min(S[mm][rf], (float)so);
        }
      }
    }
    bool ideal = false;
    for (auto& x : C.arr[d]) {
      const Tag t = tags_[x.tag];
      bool id = t.isClk && clockIdeal(t.clkEdge);
      ideal |= id;
      for (int rf = 0; rf < 2; rf++) {
        int nt = thruFlag_[pin] ? wireTag(x.tag, pin, rf) : x.tag;
        for (int mm = 0; mm < 2; mm++)
          if (x.has(mm, rf)) mergeArr(C.arr[pin], nt, mm, rf, x.t[mm][rf] + (id ? 0.f : (float)(W[mm][rf] * sdc.derate[mm][1][t.isClk ? 1 : 0])));
      }
    }
    if (ideal) C.idealClk[pin] = 1;
    first = false;
  }
  if (first) { S = {}; W = {}; }
  if (isSrc_[pin] && clkAtPin_.count(pin)) { auto sv = S; computeSource(ci, pin); C.slew[pin] = sv; }
  if (!sdc.stopClk.empty()) endClocks(C.arr[pin], pin);
}

void Sta::fullPropagate(int ci) {
  refreshOrder();
  Corner& C = corners[ci];
  // Build the RC trees first; par.tree() is not thread safe across resizes.
  if (!db.nets.empty()) par.tree(0);
  parallelDynamic((int)db.nets.size(), [&](int n, int) {
    const Net& N = db.nets[n];
    if (N.dead || isPG(N.use) || N.pins.empty()) return;
    computeNet(ci, n);
  }, 64);
  for (size_t l = 0; l + 1 < levelStart_.size(); l++) {
    int b = levelStart_[l], e = levelStart_[l + 1];
    parallelChunks(e - b, [&](int x, int y, int) { for (int k = x; k < y; k++) computePin(ci, order_[b + k]); }, 512);
  }
  (void)C;
}

void Sta::update() {
  if (corners[0].libs.empty()) fail("STA", 1, "no Liberty library has been read");
  if (graphRev_ != db.netlistRev) buildGraph();
  if (dirtyNets_.size() > db.nets.size() / 6) full_ = true;  // faster in parallel from the start
  if (full_) {
    for (size_t c = 0; c < corners.size(); c++) {
      if (corners[c].libs.empty()) fail("STA", 2, "corner %s has no Liberty library", corners[c].name.c_str());
      for (auto& n : corners[c].net) n.valid = false;
      fullPropagate((int)c);
    }
    if (!refIn_.empty() || !refOut_.empty()) checkReferences();
    parallelDynamic((int)endpoints_.size(), [&](int i, int) { updateEndpoint(endpoints_[i]); }, 64);
    full_ = false;
    dirtyNets_.clear();
    dirtyPins_.clear();
    touched_.clear();
    reqLocal_ = false;
    reqValid_ = false;
    rev_++;
  } else if (!dirtyNets_.empty() || !dirtyPins_.empty()) incrementalPropagate();
}

void Sta::incrementalPropagate() {
  std::vector<char> epDirty;
  std::vector<int> eps;
  auto markEnd = [&](int p) {
    if (epDirty.empty()) epDirty.assign(db.pins.size(), 0);
    if (isEnd_[p] && !epDirty[p]) { epDirty[p] = 1; eps.push_back(p); }
  };
  std::sort(dirtyNets_.begin(), dirtyNets_.end());
  dirtyNets_.erase(std::unique(dirtyNets_.begin(), dirtyNets_.end()), dirtyNets_.end());
  for (size_t ci = 0; ci < corners.size(); ci++) {
    Corner& C = corners[ci];
    std::vector<std::vector<int>> bucket(maxLevel_ + 2);
    std::vector<char> in(db.pins.size(), 0);
    auto push = [&](int p) { if (level_[p] >= 0 && !in[p]) { in[p] = 1; bucket[level_[p]].push_back(p); } };
    for (int n : dirtyNets_) {
      if (db.nets[n].dead || isPG(db.nets[n].use)) continue;
      computeNet((int)ci, n);
      for (int p : db.nets[n].pins) push(p);
    }
    for (int p : dirtyPins_) push(p);
    ArrVec oldA;
    for (size_t l = 0; l < bucket.size(); l++) {
      for (size_t k = 0; k < bucket[l].size(); k++) {
        int p = bucket[l][k];
        auto oldS = C.slew[p];
        oldA = C.arr[p];
        computePin((int)ci, p);
        if (reqLocal_) touched_.push_back(p);
        bool ch = oldA.size() != C.arr[p].size();
        for (int mm = 0; mm < 2 && !ch; mm++) for (int rf = 0; rf < 2; rf++) ch |= std::fabs(oldS[mm][rf] - C.slew[p][mm][rf]) > 1e-7f;
        for (size_t i = 0; i < oldA.size() && !ch; i++) {
          ch |= oldA[i].tag != C.arr[p][i].tag;
          for (int mm = 0; mm < 2 && !ch; mm++) for (int rf = 0; rf < 2; rf++) ch |= std::fabs(oldA[i].t[mm][rf] - C.arr[p][i].t[mm][rf]) > 1e-7f;
        }
        const Pin& P = db.pins[p];
        if (isEnd_[p]) markEnd(p);
        if (!ch) continue;
        if (!refIn_.empty()) { auto r = refIn_.find(p); if (r != refIn_.end()) for (int w : r->second) push(w); }
        if (!refOut_.empty()) { auto r = refOut_.find(p); if (r != refOut_.end()) for (int w : r->second) markEnd(w); }
        if (db.isDriver(p)) {
          if (P.net >= 0) for (int w : db.nets[P.net].pins) if (w != p) push(w);
        } else if (P.inst >= 0) {
          const LibCell* lc = cell(P.inst, (int)ci);
          int pt = lc ? portOfPin(p, (int)ci) : -1;
          if (pt < 0) continue;
          for (int ai : lc->arcsFrom[pt]) {
            const LibArc& a = lc->arcs[ai];
            int q = pinOfPort(P.inst, a.to, (int)ci);
            if (q < 0) continue;
            if (isCheckArc(a.type)) markEnd(q);
            else if (arcEnabled(P.inst, *lc, a)) push(q);
          }
        }
      }
    }
  }
  for (int p : eps) { updateEndpoint(p); if (reqLocal_) touched_.push_back(p); }
  dirtyNets_.clear();
  dirtyPins_.clear();
  reqValid_ = false;
}

// ---------------------------------------------------------------- checks

Sta::Rel Sta::relation(int la, int cb) {
  std::lock_guard<std::mutex> lk(*tagMu_);
  auto key = std::make_pair(la, cb);
  auto it = relCache_.find(key);
  if (it != relCache_.end()) return it->second;
  Rel r;
  const Clock &A = sdc.clocks[la / 2], &B = sdc.clocks[cb / 2];
  double pa = A.period, pb = B.period, a = A.wave[la % 2], b = B.wave[cb % 2];
  if (!sdc.falseClockPairs.count({la / 2, cb / 2}) && pa > 0 && pb > 0) {
    int na = 1;
    double eps = 1e-6 * std::max(pa, pb);
    for (na = 1; na <= 1000; na++) {
      double q = na * pa / pb;
      if (std::fabs(q - std::round(q)) * pb < eps * 10) break;
    }
    double best = 1e30, hold = -1e30;
    for (int i = 0; i < na; i++) {
      double tl = a + i * pa;
      double j = std::floor((tl - b) / pb + 1e-6) + 1;
      double tc = b + j * pb;
      while (tc - tl > pb + eps) tc -= pb;
      while (tc - tl <= eps) tc += pb;
      best = std::min(best, tc - tl);
      hold = std::max(hold, std::max(tc - pb - tl, tc - (tl + pa)));
    }
    r.setup = best;
    r.hold = hold;
    r.valid = true;
  }
  relCache_[key] = r;
  return r;
}

bool Sta::matchExc(const PathException& e, int id, const Tag& t, int endPin, int endRf, int captureEdge) const {
  if (e.endRf >= 0 && e.endRf != endRf) return false;
  int stage = -1;
  if (e.needsState()) for (auto& s : excStates_[t.exc]) if (s.first == id) stage = s.second;
  if (e.hasFrom) {
    bool ok = false;
    if (!e.from.pins.empty() && stage >= 0) ok = true;
    if (!e.from.clocks.empty() && t.clkEdge >= 0 && e.from.clocks.count(t.clkEdge / 2) && (e.fromRf < 0 || t.clkEdge % 2 == e.fromRf)) ok = true;
    if (!ok) return false;
  }
  if (!e.thru.empty() && stage < (int)e.thru.size()) return false;
  if (e.hasTo) {
    bool ok = e.to.pins.count(endPin) && (e.toRf < 0 || e.toRf == endRf);
    if (!ok && captureEdge >= 0 && e.to.clocks.count(captureEdge / 2) && (e.toRf < 0 || captureEdge % 2 == e.toRf)) ok = true;
    if (!ok) return false;
  }
  return true;
}

bool Sta::resolveExc(const Tag& t, int endPin, int endRf, int captureEdge, int mm, double& launchTime, double& captureTime, bool& maxDelay) {
  maxDelay = false;
  if (sdc.exceptions.empty()) return true;
  int sS = -1, sH = -1, sD = -1;
  int nS = 1, nH = 0;
  bool stS = false, stH = true;
  double dv = 0;
  for (size_t k = 0; k < sdc.exceptions.size(); k++) {
    const PathException& e = sdc.exceptions[k];
    if (e.type == PathException::GROUP) continue;
    if (!matchExc(e, (int)k, t, endPin, endRf, captureEdge)) continue;
    int sp = e.specificity();
    if (e.type == PathException::FALSE_PATH) { if (mm == MAX ? e.setup : e.hold) return false; }
    else if (e.type == PathException::MAX_DELAY) { if (mm == MAX && sp >= sD) { sD = sp; dv = e.value; } }
    else if (e.type == PathException::MIN_DELAY) { if (mm == MIN && sp >= sD) { sD = sp; dv = e.value; } }
    else {
      if (e.setup && sp >= sS) { sS = sp; nS = e.mult; stS = e.startClk; }
      if (e.hold && !e.setup && sp >= sH) { sH = sp; nH = e.mult; stH = e.startClk; }
    }
  }
  if (sD >= 0) { maxDelay = true; captureTime = launchTime + dv; return true; }
  if (t.clkEdge < 0 || captureEdge < 0) return true;
  double pl = sdc.clocks[t.clkEdge / 2].period, pc = sdc.clocks[captureEdge / 2].period;
  captureTime += (nS - 1) * (stS ? pl : pc);
  if (mm == MIN) captureTime -= nH * (stH ? pl : pc);
  return true;
}

double Sta::crprCredit(int ci, const Tag& L, int capturePin, int captureTag, int captureRf, int) {
  if (!useCrpr_ || L.crpr < 0 || capturePin < 0) return 0;
  const Tag& ct = tags_[captureTag];
  if (clockIdeal(ct.clkEdge)) return 0;
  // Walk the capture clock path and remember it.
  auto walk = [&](int pin, int tag, int rf, std::vector<std::array<int, 3>>& out) {
    int guard = 0;
    while (pin >= 0 && guard++ < 10000) {
      if (db.isDriver(pin)) out.push_back({pin, tag, rf});
      int pp, pt, pr;
      if (!prevPoint(ci, pin, tag, MAX, rf, pp, pt, pr)) break;
      pin = pp; tag = pt; rf = pr;
    }
  };
  std::vector<std::array<int, 3>> a, b;
  walk(capturePin, captureTag, captureRf, a);
  // Launch side: the clock tag at the launching buffer.
  for (auto& x : corners[ci].arr[L.crpr]) {
    const Tag& t = tags_[x.tag];
    if (!t.isClk || t.clkEdge != L.clkEdge) continue;
    for (int rf = 0; rf < 2; rf++) if (x.has(MAX, rf)) { walk(L.crpr, x.tag, rf, b); break; }
    break;
  }
  for (auto& q : b)
    for (auto& r : a)
      if (q[0] == r[0]) {
        for (auto& x : corners[ci].arr[q[0]])
          if (x.tag == q[1] && x.has(MAX, q[2]) && x.has(MIN, q[2])) return std::max(0.f, x.t[MAX][q[2]] - x.t[MIN][q[2]]);
        return 0;
      }
  return 0;
}

void Sta::evalEndpoint(int ci, int pin, const std::function<void(const EndEval&)>& fn) {
  Corner& C = corners[ci];
  const Pin& P = db.pins[pin];
  EndEval e;
  e.corner = ci;
  auto uncOf = [&](int le, int ce, int mm) {
    const Clock& k = sdc.clocks[ce / 2];
    double u = mm == MAX ? k.uncSetup : k.uncHold;
    if (le >= 0) for (auto& x : sdc.interUnc) if (x.from == le / 2 && x.to == ce / 2 && (mm == MAX ? x.hasSetup : x.hasHold)) u = mm == MAX ? x.setup : x.hold;
    return u;
  };
  // Launch and capture time of one data edge. Without edges in the exceptions one answer serves both.
  double lt = 0, ctm = 0;
  bool md = false, timed = false;
  auto cycle = [&](const Tag& t, int rf, int ce, int mm, double rel) {
    if (rf == RISE || excEdges_) {
      lt = t.clkEdge >= 0 ? sdc.clocks[t.clkEdge / 2].wave[t.clkEdge % 2] : 0;
      ctm = lt + rel;
      timed = resolveExc(t, pin, rf, ce, mm, lt, ctm, md);
    }
    return timed;
  };
  if (P.inst < 0) {
    auto it = outDelAtPin_.find(pin);
    for (auto& d : C.arr[pin]) {
      const Tag t = tags_[d.tag];
      bool used = false;
      if (it != outDelAtPin_.end() && t.clkEdge >= 0) {
        for (int k : it->second) {
          const IoDelay& D = sdc.outDelays[k];
          for (int ce : ioEdges(D, ci)) {
            Rel r = relation(t.clkEdge, ce);
            for (int mm = 0; mm < 2; mm++) {
              if (!D.has[mm]) continue;
              int refTag = -1;
              double lat = ioLatency(D, ce, ci, 1 - mm, &refTag);
              for (int rf = 0; rf < 2; rf++) {
                if (!cycle(t, rf, ce, mm, mm == MAX ? r.setup : r.hold)) { used = true; continue; }
                if (!r.valid && !md) continue;
                used = true;
                if (!d.has(mm, rf)) continue;
                e.mm = mm; e.rf = rf; e.data = &d; e.clkTag = refTag; e.captureEdge = ce;
                e.check = D.v[mm][rf];
                e.unc = uncOf(t.clkEdge, ce, mm);
                e.crpr = refTag >= 0 ? crprCredit(ci, t, D.refPin, refTag, D.clockFall ? FALL : RISE, mm) : 0;
                e.captureTime = ctm; e.launchTime = lt; e.captureArr = lat;
                e.capturePin = refTag >= 0 ? D.refPin : -1; e.captureRf = D.clockFall ? FALL : RISE; e.arc = nullptr; e.od = &D; e.maxDelay = md;
                e.required = ctm + lat - e.check + (mm == MAX ? e.crpr - e.unc : e.unc - e.crpr);
                e.slack = mm == MAX ? e.required - d.t[mm][rf] : d.t[mm][rf] - e.required;
                fn(e);
              }
            }
          }
        }
      }
      if (used) continue;
      // set_max_delay / set_min_delay on an otherwise unconstrained output.
      for (int mm = 0; mm < 2; mm++)
        for (int rf = 0; rf < 2; rf++) {
          if (!cycle(t, rf, -1, mm, 0) || !md || !d.has(mm, rf)) continue;
          e.mm = mm; e.rf = rf; e.data = &d; e.clkTag = -1; e.captureEdge = -1; e.check = 0; e.crpr = 0; e.unc = 0;
          e.captureTime = ctm; e.launchTime = lt; e.captureArr = 0; e.capturePin = -1; e.captureRf = 0; e.arc = nullptr; e.od = nullptr; e.maxDelay = true;
          e.required = ctm;
          e.slack = mm == MAX ? e.required - d.t[mm][rf] : d.t[mm][rf] - e.required;
          fn(e);
        }
    }
    return;
  }
  const LibCell* lc = cell(P.inst, ci);
  int pt = lc ? portOfPin(pin, ci) : -1;
  if (pt < 0) return;
  for (int ai : lc->arcsTo[pt]) {
    const LibArc& a = lc->arcs[ai];
    int mm = isSetupLike(a.type) ? MAX : isHoldLike(a.type) ? MIN : -1;
    if (mm < 0) continue;
    int cp = pinOfPort(P.inst, a.from, ci);
    if (cp < 0) continue;
    int crf = (a.type == ArcType::SETUP_RISE || a.type == ArcType::HOLD_RISE || a.type == ArcType::RECOVERY_RISE || a.type == ArcType::REMOVAL_RISE) ? RISE : FALL;
    for (auto& k : C.arr[cp]) {
      const Tag kt = tags_[k.tag];
      if (!kt.isClk || !k.has(1 - mm, crf)) continue;
      double cs = C.idealClk[cp] ? sdc.clocks[kt.clkEdge / 2].slew[1 - mm][crf] : C.slew[cp][1 - mm][crf];
      double lat = k.t[1 - mm][crf] - sdc.clocks[kt.clkEdge / 2].wave[kt.clkEdge % 2];
      for (auto& d : C.arr[pin]) {
        const Tag t = tags_[d.tag];
        Rel r;
        if (t.clkEdge >= 0) r = relation(t.clkEdge, kt.clkEdge);
        double unc = uncOf(t.clkEdge, kt.clkEdge, mm);
        double crpr = -1;
        for (int rf = 0; rf < 2; rf++) {
          if (!cycle(t, rf, kt.clkEdge, mm, mm == MAX ? r.setup : r.hold)) continue;
          if ((!r.valid && !md) || !d.has(mm, rf) || a.delay[rf].empty()) continue;
          if (crpr < 0) crpr = crprCredit(ci, t, cp, k.tag, crf, mm);
          e.mm = mm; e.rf = rf; e.data = &d; e.clkTag = k.tag; e.captureEdge = kt.clkEdge;
          e.check = a.delay[rf].eval(cs, C.slew[pin][mm][rf]);
          e.unc = unc; e.crpr = crpr;
          e.captureTime = ctm; e.launchTime = lt; e.captureArr = lat;
          e.capturePin = cp; e.captureRf = crf; e.arc = &a; e.od = nullptr; e.maxDelay = md;
          if (mm == MAX) { e.required = ctm + lat - unc - e.check + crpr; e.slack = e.required - d.t[mm][rf]; }
          else { e.required = ctm + lat + unc + e.check - crpr; e.slack = d.t[mm][rf] - e.required; }
          fn(e);
        }
      }
    }
  }
}

void Sta::updateEndpoint(int pin) {
  std::array<float, 2> s = {kUnset, kUnset};
  std::array<int8_t, 2> w = {0, 0};
  for (size_t c = 0; c < corners.size(); c++)
    evalEndpoint((int)c, pin, [&](const EndEval& e) { if (e.slack < s[e.mm]) { s[e.mm] = (float)e.slack; w[e.mm] = (int8_t)c; } });
  epSlack_[pin] = s;
  epCorner_[pin] = w;
}

double Sta::worstSlack(int mm) {
  update();
  float w = kUnset;
  for (int p : endpoints_) w = std::min(w, epSlack_[p][mm]);
  return w;
}
double Sta::wns(int mm) { double w = worstSlack(mm); return w > 0 ? 0 : w; }
double Sta::tns(int mm) {
  update();
  double t = 0;
  for (int p : endpoints_) if (epSlack_[p][mm] < 0) t += epSlack_[p][mm];
  return t;
}
int Sta::violations(int mm) {
  update();
  int k = 0;
  for (int p : endpoints_) k += epSlack_[p][mm] < 0;
  return k;
}
std::vector<int> Sta::violatingEndpoints(int mm, double margin) {
  update();
  std::vector<int> v;
  for (int p : endpoints_) if (epSlack_[p][mm] < margin) v.push_back(p);
  std::sort(v.begin(), v.end(), [&](int a, int b) { return epSlack_[a][mm] != epSlack_[b][mm] ? epSlack_[a][mm] < epSlack_[b][mm] : a < b; });
  return v;
}

// ---------------------------------------------------------------- required times

void Sta::startRequired(int ci, int p) {
  Corner& C = corners[ci];
  C.req[p] = C.arr[p];
  for (auto& a : C.req[p]) { a.t[MAX][0] = a.t[MAX][1] = kUnset; a.t[MIN][0] = a.t[MIN][1] = -kUnset; }
  if (!isEnd_[p]) return;
  evalEndpoint(ci, p, [&](const EndEval& e) {
    Arr& r = C.req[p][e.data - C.arr[p].data()];
    float v = (float)e.required;
    r.t[e.mm][e.rf] = e.mm == MAX ? std::min(r.t[e.mm][e.rf], v) : std::max(r.t[e.mm][e.rf], v);
  });
}

void Sta::pullRequired(int ci, int u) {
  Corner& C = corners[ci];
  auto findReq = [&](int pin, int tag) -> Arr* { for (auto& r : C.req[pin]) if (r.tag == tag) return &r; return nullptr; };
  const Pin& P = db.pins[u];
  ArrVec& R = C.req[u];
  if (!R.empty()) {
    if (db.isDriver(u)) {
      if (P.net >= 0) for (int w : db.nets[P.net].pins) {
        if (db.isDriver(w)) continue;
        for (auto& r : R) {
          const Tag t = tags_[r.tag];
          bool id = t.isClk && clockIdeal(t.clkEdge);
          for (int rf = 0; rf < 2; rf++) {
            Arr* q = findReq(w, wireTag(r.tag, w, rf));
            if (!q) continue;
            r.t[MAX][rf] = std::min(r.t[MAX][rf], q->t[MAX][rf] - (id ? 0.f : (float)(C.wireDelay[w][MAX][rf] * sdc.derate[MAX][1][t.isClk])));
            r.t[MIN][rf] = std::max(r.t[MIN][rf], q->t[MIN][rf] - (id ? 0.f : (float)(C.wireDelay[w][MIN][rf] * sdc.derate[MIN][1][t.isClk])));
          }
        }
      }
    } else if (P.inst >= 0) {
      const LibCell* lc = cell(P.inst, ci);
      int pt = lc ? portOfPin(u, ci) : -1;
      if (pt >= 0) for (int ai : lc->arcsFrom[pt]) {
        const LibArc& a = lc->arcs[ai];
        if (!arcEnabled(P.inst, *lc, a)) continue;
        int v = pinOfPort(P.inst, a.to, ci);
        const Corner::ArcD& ad = C.arcD[arcBase_[P.inst] + ai];
        for (auto& r : R)
          for (int ri = 0; ri < 2; ri++) {
            bool oe[2];
            outEdges(a, ri, oe);
            if (!oe[0] && !oe[1]) continue;
            const Tag& t = tags_[r.tag];
            int nt = -1;
            for (int ro = 0; ro < 2; ro++) {
              if (!oe[ro] || a.delay[ro].empty()) continue;
              if (nt < 0 || excEdges_) nt = transitTag(r.tag, a, u, v, ri, ro);
              Arr* q = nt < 0 ? nullptr : findReq(v, nt);
              if (!q) continue;
              bool id = t.isClk && clockIdeal(t.clkEdge) && tags_[nt].isClk;
              r.t[MAX][ri] = std::min(r.t[MAX][ri], q->t[MAX][ro] - (id ? 0.f : (float)(ad.d[MAX][ri][ro] * sdc.derate[MAX][0][t.isClk])));
              r.t[MIN][ri] = std::max(r.t[MIN][ri], q->t[MIN][ro] - (id ? 0.f : (float)(ad.d[MIN][ri][ro] * sdc.derate[MIN][0][t.isClk])));
            }
          }
      }
    }
  }
  float sx = kUnset, sn = kUnset;
  for (size_t i = 0; i < C.arr[u].size(); i++)
    for (int rf = 0; rf < 2; rf++) {
      const Arr &a = C.arr[u][i], &r = C.req[u][i];
      if (a.has(MAX, rf) && r.t[MAX][rf] < kUnset / 2) sx = std::min(sx, r.t[MAX][rf] - a.t[MAX][rf]);
      if (a.has(MIN, rf) && r.t[MIN][rf] > -kUnset / 2) sn = std::min(sn, a.t[MIN][rf] - r.t[MIN][rf]);
    }
  C.slack[u] = {sn, sx};
}

void Sta::requiredCorner(int ci) {
  Corner& C = corners[ci];
  size_t N = db.pins.size();
  C.req.resize(N);
  C.slack.assign(N, {kUnset, kUnset});
  parallelChunks((int)N, [&](int b, int e, int) { for (int p = b; p < e; p++) startRequired(ci, p); });
  for (size_t l = levelStart_.size() - 1; l-- > 0;) {
    int b = levelStart_[l], e = levelStart_[l + 1];
    parallelChunks(e - b, [&](int x, int y, int) { for (int k = x; k < y; k++) pullRequired(ci, order_[b + k]); }, 256);
  }
}

// Repairs the required times around the pins that were recomputed.
void Sta::requiredLocal(int ci) {
  Corner& C = corners[ci];
  if (C.req.size() < db.pins.size()) { C.req.resize(db.pins.size()); C.slack.resize(db.pins.size(), {kUnset, kUnset}); }
  std::vector<std::vector<int>> bucket(maxLevel_ + 2);
  std::vector<char> in(db.pins.size(), 0);
  auto push = [&](int p) { if (p >= 0 && level_[p] >= 0 && !in[p]) { in[p] = 1; bucket[level_[p]].push_back(p); } };
  auto pushFanin = [&](int u) {
    const Pin& P = db.pins[u];
    if (db.isDriver(u)) {
      if (P.inst < 0) return;
      const LibCell* lc = cell(P.inst, ci);
      int pt = lc ? portOfPin(u, ci) : -1;
      if (pt >= 0) for (int ai : lc->arcsTo[pt]) push(pinOfPort(P.inst, lc->arcs[ai].from, ci));
    } else if (P.net >= 0) for (int w : db.nets[P.net].pins) if (db.isDriver(w)) push(w);
  };
  for (int p : touched_) push(p);
  std::vector<int> all;
  std::vector<char> hot(db.pins.size(), 0);
  for (int p : touched_) if (!hot[p]) { hot[p] = 1; pushFanin(p); }
  ArrVec old;
  for (size_t l = bucket.size(); l-- > 0;)
    for (size_t k = 0; k < bucket[l].size(); k++) {
      int u = bucket[l][k];
      old = C.req[u];
      startRequired(ci, u);
      pullRequired(ci, u);
      bool ch = old.size() != C.req[u].size();
      for (size_t i = 0; i < old.size() && !ch; i++) {
        ch |= old[i].tag != C.req[u][i].tag;
        for (int mm = 0; mm < 2 && !ch; mm++) for (int rf = 0; rf < 2; rf++) ch |= std::fabs(old[i].t[mm][rf] - C.req[u][i].t[mm][rf]) > 1e-7f;
      }
      if (ch) pushFanin(u);
    }
}

void Sta::updateRequired() {
  update();
  if (reqValid_) return;
  refreshOrder();
  if (reqLocal_ && touched_.size() < db.pins.size() / 8) for (size_t c = 0; c < corners.size(); c++) requiredLocal((int)c);
  else for (size_t c = 0; c < corners.size(); c++) requiredCorner((int)c);
  touched_.clear();
  reqLocal_ = true;
  reqValid_ = true;
}

float Sta::edgeSlack(int pin, int rf, int mm) {
  updateRequired();
  float s = kUnset;
  for (auto& c : corners)
    for (size_t i = 0; i < c.arr[pin].size() && i < c.req[pin].size(); i++) {
      const Arr &a = c.arr[pin][i], &r = c.req[pin][i];
      if (a.has(mm, rf) && std::fabs(r.t[mm][rf]) < kUnset / 2) s = std::min(s, mm == MAX ? r.t[mm][rf] - a.t[mm][rf] : a.t[mm][rf] - r.t[mm][rf]);
    }
  return s;
}

float Sta::pinSlack(int pin, int mm) {
  updateRequired();
  float s = kUnset;
  for (auto& c : corners) s = std::min(s, c.slack[pin][mm]);
  return s;
}
float Sta::pinSlew(int pin, int mm) {
  update();
  float s = mm == MAX ? 0 : kUnset;
  for (auto& c : corners) for (int rf = 0; rf < 2; rf++) s = mm == MAX ? std::max(s, c.slew[pin][mm][rf]) : std::min(s, c.slew[pin][mm][rf]);
  return s;
}
float Sta::pinArrival(int pin, int mm) {
  update();
  float s = mm == MAX ? -kUnset : kUnset;
  for (auto& c : corners)
    for (auto& a : c.arr[pin]) for (int rf = 0; rf < 2; rf++) if (a.has(mm, rf)) s = mm == MAX ? std::max(s, a.t[mm][rf]) : std::min(s, a.t[mm][rf]);
  return s;
}
float Sta::netCap(int net, int c) {
  update();
  if (!corners[c].net[net].valid) computeNet(c, net);
  return std::max(corners[c].net[net].c[0], corners[c].net[net].c[1]);
}
bool Sta::isClockPin(int pin) {
  update();
  for (auto& a : corners[0].arr[pin]) if (tags_[a.tag].isClk) return true;
  return false;
}
bool Sta::isClockNet(int net) {
  int d = db.netDriver(net);
  return d >= 0 && isClockPin(d);
}
int Sta::clockOfPin(int pin) {
  update();
  for (auto& a : corners[0].arr[pin]) if (tags_[a.tag].isClk) return tags_[a.tag].clkEdge / 2;
  return -1;
}
double Sta::clockArrival(int pin, int mm, int c) {
  update();
  double r = mm == MAX ? -kUnset : kUnset;
  bool any = false;
  for (auto& a : corners[c].arr[pin]) {
    const Tag& t = tags_[a.tag];
    if (!t.isClk || t.clkEdge % 2) continue;
    double w = sdc.clocks[t.clkEdge / 2].wave[0];
    for (int rf = 0; rf < 2; rf++)
      if (a.has(mm, rf)) { any = true; r = mm == MAX ? std::max(r, a.t[mm][rf] - w) : std::min(r, a.t[mm][rf] - w); }
  }
  return any ? r : 0;
}

// ---------------------------------------------------------------- design rule limits

const LibCell* Sta::drivingCell(int pin, int& outPort, double& inSlew) const {
  auto it = sdc.portDrive.find(pin);
  const LibCell* lc = it == sdc.portDrive.end() ? nullptr : findLibCell(it->second.cell);
  if (!lc) return nullptr;
  outPort = it->second.toPort.empty() ? -1 : lc->findPort(it->second.toPort);
  for (size_t j = 0; j < lc->ports.size() && outPort < 0; j++) if (lc->ports[j].dir == PinDir::OUTPUT) outPort = (int)j;
  inSlew = std::max(it->second.inSlew[RISE], it->second.inSlew[FALL]);
  return outPort < 0 ? nullptr : lc;
}
double Sta::slewLimit(int pin, int c) const {
  double l = kUnset;
  if (const LibPort* p = port(pin, c)) if (p->maxTran > 0) l = p->maxTran;
  if (sdc.maxTran > 0) l = std::min(l, sdc.maxTran);
  auto it = sdc.pinMaxTran.find(pin);
  if (it != sdc.pinMaxTran.end()) l = std::min(l, it->second);
  if (!sdc.clkMaxTran.empty() && (size_t)pin < corners[c].arr.size())
    for (auto& x : corners[c].arr[pin]) {
      const Tag& t = tags_[x.tag];
      auto k = t.clkEdge < 0 ? sdc.clkMaxTran.end() : sdc.clkMaxTran.find(t.clkEdge / 2);
      if (k != sdc.clkMaxTran.end() && k->second[t.isClk ? 0 : 1] > 0) l = std::min(l, k->second[t.isClk ? 0 : 1]);
    }
  return l;
}
double Sta::capLimit(int pin, int c) const {
  double l = kUnset;
  if (const LibPort* p = port(pin, c)) if (p->maxCap > 0) l = p->maxCap;
  if (sdc.maxCap > 0) l = std::min(l, sdc.maxCap);
  auto it = sdc.pinMaxCap.find(pin);
  if (it != sdc.pinMaxCap.end()) l = std::min(l, it->second);
  return l;
}
double Sta::fanoutLimit(int pin) const {
  double l = kUnset;
  if (const LibPort* p = port(pin)) if (p->maxFanout > 0) l = p->maxFanout;
  if (sdc.maxFanout > 0) l = std::min(l, sdc.maxFanout);
  auto it = sdc.pinMaxFanout.find(pin);
  if (it != sdc.pinMaxFanout.end()) l = std::min(l, it->second);
  return l;
}
void Sta::drvViolations(std::vector<DrvItem>& out) {
  update();
  out.clear();
  for (size_t n = 0; n < db.nets.size(); n++) {
    const Net& N = db.nets[n];
    if (N.dead || isPG(N.use) || N.use == Use::TIEOFF) continue;
    int d = db.netDriver((int)n);
    if (d < 0) continue;
    bool idealClk = false;
    for (auto& c : corners) idealClk |= c.idealClk[d];
    if (idealClk) continue;
    if (constVal_[d] != 2) continue;
    double wv = 0, wl = 0;
    int wp = -1;
    for (int p : N.pins)
      for (size_t c = 0; c < corners.size(); c++) {
        double lim = slewLimit(p, (int)c);
        if (lim >= kUnset / 2) continue;
        double s = std::max(corners[c].slew[p][MAX][0], corners[c].slew[p][MAX][1]);
        if (s > lim * 1.0001 && s - lim > wv - wl) { wv = s; wl = lim; wp = p; }
      }
    if (wp >= 0) out.push_back({wp, wv, wl, 0});
    for (size_t c = 0; c < corners.size(); c++) {
      double lim = capLimit(d, (int)c), v = std::max(corners[c].net[n].c[0], corners[c].net[n].c[1]);
      if (v > lim * 1.0001) { out.push_back({d, v, lim, 1}); break; }
    }
    double fl = fanoutLimit(d);
    int fo = (int)N.pins.size() - 1;
    if (fl < kUnset / 2 && fo > fl) out.push_back({d, (double)fo, fl, 2});
  }
  std::sort(out.begin(), out.end(), [](const DrvItem& a, const DrvItem& b) { return a.kind != b.kind ? a.kind < b.kind : a.limit - a.value < b.limit - b.value; });
}

// ---------------------------------------------------------------- paths

bool Sta::prevPoint(int ci, int pin, int tag, int mm, int rf, int& ppin, int& ptag, int& prf) {
  Corner& C = corners[ci];
  const Pin& P = db.pins[pin];
  const Arr* me = nullptr;
  for (auto& a : C.arr[pin]) if (a.tag == tag) me = &a;
  if (!me) return false;
  if (isSrc_[pin] && (clkAtPin_.count(pin) || P.inst < 0)) return false;
  float target = me->t[mm][rf];
  float best = 1e30f;
  auto consider = [&](int u, int ut, int ur, float arrive) {
    float d = std::fabs(arrive - target);
    if (d < best) { best = d; ppin = u; ptag = ut; prf = ur; }
  };
  if (!db.isDriver(pin)) {
    if (P.net < 0) return false;
    for (int d : db.nets[P.net].pins) {
      if (!db.isDriver(d)) continue;
      for (auto& x : C.arr[d]) {
        if (!x.has(mm, rf)) continue;
        const Tag t = tags_[x.tag];
        if (wireTag(x.tag, pin, rf) != tag) continue;
        bool id = t.isClk && clockIdeal(t.clkEdge);
        consider(d, x.tag, rf, x.t[mm][rf] + (id ? 0.f : (float)(C.wireDelay[pin][mm][rf] * sdc.derate[mm][1][t.isClk])));
      }
    }
    return best < 1e29f;
  }
  if (P.inst < 0) return false;
  const LibCell* lc = cell(P.inst, ci);
  int pt = lc ? portOfPin(pin, ci) : -1;
  if (pt < 0) return false;
  for (int ai : lc->arcsTo[pt]) {
    const LibArc& a = lc->arcs[ai];
    if (!arcEnabled(P.inst, *lc, a)) continue;
    int u = pinOfPort(P.inst, a.from, ci);
    const Corner::ArcD& ad = C.arcD[arcBase_[P.inst] + ai];
    for (int ri = 0; ri < 2; ri++) {
      bool oe[2];
      outEdges(a, ri, oe);
      if (!oe[rf] || a.delay[rf].empty()) continue;
      for (auto& x : C.arr[u]) {
        if (!x.has(mm, ri)) continue;
        int nt = transitTag(x.tag, a, u, pin, ri, rf);
        if (nt != tag) continue;
        const Tag& t = tags_[x.tag];
        bool id = t.isClk && clockIdeal(t.clkEdge) && tags_[nt].isClk;
        consider(u, x.tag, ri, x.t[mm][ri] + (id ? 0.f : (float)(ad.d[mm][ri][rf] * sdc.derate[mm][0][t.isClk])));
      }
    }
  }
  return best < 1e29f;
}

void Sta::tracePath(int ci, int pin, int tag, int mm, int rf, std::vector<PathPoint>& pts, int& rootTag) {
  Corner& C = corners[ci];
  int guard = 0;
  while (guard++ < 100000) {
    PathPoint q;
    q.pin = pin;
    q.rf = rf;
    for (auto& a : C.arr[pin]) if (a.tag == tag) q.arrival = a.t[mm][rf];
    q.isClk = tags_[tag].isClk;
    q.slew = C.idealClk[pin] && q.isClk ? 0 : C.slew[pin][mm][rf];
    q.cellArc = db.isDriver(pin) && db.pins[pin].inst >= 0;
    if (db.isDriver(pin) && db.pins[pin].net >= 0) {
      q.cap = C.net[db.pins[pin].net].c[rf];
      q.fanout = (int)db.nets[db.pins[pin].net].pins.size() - 1;
    }
    pts.push_back(q);
    rootTag = tag;
    int pp = -1, ptg = -1, prf = 0;
    if (!prevPoint(ci, pin, tag, mm, rf, pp, ptg, prf)) break;
    pin = pp; tag = ptg; rf = prf;
  }
  std::reverse(pts.begin(), pts.end());
}

void Sta::fillPath(TimingPath& p, const EndEval& e, int endPin) {
  p.corner = e.corner;
  p.mm = e.mm;
  p.endPin = endPin;
  p.endRf = e.rf;
  p.tag = e.data->tag;
  p.clkTag = e.clkTag;
  p.launchEdge = tags_[p.tag].clkEdge;
  p.captureEdge = e.captureEdge;
  p.slack = e.slack;
  p.arrival = e.data->t[e.mm][e.rf];
  p.required = e.required;
  p.captureTime = e.captureTime;
  p.launchTime = e.launchTime;
  p.captureLatency = e.captureArr;
  p.check = e.check;
  p.uncertainty = e.unc;
  p.crpr = e.crpr;
  p.isOutputDelay = e.od != nullptr;
  p.isMaxDelay = e.maxDelay;
  p.capturePin = e.capturePin;
  p.captureRf = e.captureRf;
  if (e.arc) {
    switch (e.arc->type) {
      case ArcType::SETUP_RISE: case ArcType::SETUP_FALL: p.checkName = "library setup time"; break;
      case ArcType::HOLD_RISE: case ArcType::HOLD_FALL: p.checkName = "library hold time"; break;
      case ArcType::RECOVERY_RISE: case ArcType::RECOVERY_FALL: p.checkName = "library recovery time"; break;
      default: p.checkName = "library removal time"; break;
    }
  } else if (e.od) p.checkName = "output external delay";
}

std::vector<TimingPath> Sta::findGroupPaths(int mm, int count, double limit, int exc, const std::function<bool(const TimingPath&)>& filter) {
  update();
  std::vector<TimingPath> v;
  for (int p : endpoints_) {
    TimingPath t;
    if (!worstPathTo(p, mm, t, exc) || t.slack > limit) continue;
    if (filter && !filter(t)) continue;
    v.push_back(std::move(t));
  }
  std::sort(v.begin(), v.end(), [](const TimingPath& a, const TimingPath& b) { return a.slack != b.slack ? a.slack < b.slack : a.endPin < b.endPin; });
  if ((int)v.size() > count) v.resize(count);
  return v;
}

bool Sta::worstPathTo(int endPin, int mm, TimingPath& p, int onlyExc) {
  update();
  bool found = false;
  double best = 1e30;
  EndEval keep{};
  for (size_t c = 0; c < corners.size(); c++)
    if (pathCorner < 0 || pathCorner == (int)c) evalEndpoint((int)c, endPin, [&](const EndEval& e) {
      if (e.mm != mm || e.slack >= best) return;
      if (onlyExc >= 0 && !matchExc(sdc.exceptions[onlyExc], onlyExc, tags_[e.data->tag], endPin, e.rf, e.captureEdge)) return;
      best = e.slack; keep = e; found = true;
    });
  if (!found) return false;
  p = TimingPath();
  fillPath(p, keep, endPin);
  int root = p.tag;
  tracePath(p.corner, endPin, p.tag, mm, p.endRf, p.points, root);
  // The startpoint is the register clock pin or the input port.
  p.startPin = p.points.empty() ? -1 : p.points[0].pin;
  for (size_t i = 0; i + 1 < p.points.size(); i++) if (p.points[i].isClk && !p.points[i + 1].isClk) p.startPin = p.points[i].pin;
  if (p.startPin >= 0 && db.pins[p.startPin].inst < 0) {
    auto it = inDelAtPin_.find(p.startPin);
    if (it != inDelAtPin_.end() && !clkAtPin_.count(p.startPin))
      for (int k : it->second) {
        const IoDelay& d = sdc.inDelays[k];
        for (int edge : ioEdges(d, p.corner)) if (edge == p.launchEdge && d.has[mm]) { p.inputDelayClk = edge / 2; p.inputDelay = d.v[mm][p.points[0].rf]; p.inputLatency = ioLatency(d, edge, p.corner, mm); }
        if (p.launchEdge < 0 && d.has[mm]) p.inputDelay = d.v[mm][p.points[0].rf];
      }
  }
  if (p.capturePin >= 0) { int r2 = p.clkTag; tracePath(p.corner, p.capturePin, p.clkTag, 1 - mm, p.captureRf, p.clkPoints, r2); }
  p.group = p.captureEdge >= 0 ? sdc.clocks[p.captureEdge / 2].name : "**default**";
  for (size_t k = 0; k < sdc.exceptions.size(); k++) {
    const PathException& e = sdc.exceptions[k];
    if (e.type == PathException::GROUP && (int)k != onlyExc && matchExc(e, (int)k, tags_[p.tag], endPin, p.endRf, p.captureEdge)) p.group = e.group;
  }
  return true;
}

std::vector<TimingPath> Sta::findPaths(int mm, int count, double limit, const std::function<bool(const TimingPath&)>& filter, int) {
  update();
  std::vector<std::pair<float, int>> v;
  for (int p : endpoints_) {
    float s = epSlack_[p][mm];
    if (pathCorner >= 0 && corners.size() > 1 && s < kUnset / 2) {
      s = kUnset;
      evalEndpoint(pathCorner, p, [&](const EndEval& e) { if (e.mm == mm) s = std::min(s, (float)e.slack); });
    }
    if (s < kUnset / 2 && s <= limit) v.push_back({s, p});
  }
  std::sort(v.begin(), v.end());
  std::vector<TimingPath> out;
  for (auto& x : v) {
    if ((int)out.size() >= count) break;
    TimingPath t;
    if (!worstPathTo(x.second, mm, t)) continue;
    if (filter && !filter(t)) continue;
    out.push_back(std::move(t));
  }
  return out;
}

std::string Sta::pathClass(const TimingPath& p) const {
  bool in = p.startPin >= 0 && db.pins[p.startPin].inst < 0;
  bool out = db.pins[p.endPin].inst < 0;
  if (!out) {
    const LibCell* lc = cell(db.pins[p.endPin].inst);
    if (lc && lc->isICG) return in ? "in2cgate" : "reg2cgate";
  }
  return std::string(in ? "in" : "reg") + "2" + (out ? "out" : "reg");
}

}  // namespace hue

#include "rsz/rsz.h"

#include <algorithm>
#include <cmath>

#include "util/log.h"
#include "util/parallel.h"

namespace hue {

// ---------------------------------------------------------------- library

static bool specialBuffer(const std::string& n) {
  std::string l;
  for (char c : n) l += (char)tolower((unsigned char)c);
  for (const char* k : {"clk", "dly", "delay", "hold", "probe", "lpflow", "iso", "lvl"}) if (l.find(k) != std::string::npos) return true;
  return false;
}

bool Resizer::usable(const LibCell* lc, int macro) const {
  return lc && !lc->dontUse && macro >= 0 && !db_.macros[macro].fromLiberty;
}

const std::vector<int>& Resizer::sizes(int macro) {
  const LibCell* lc = sta_.cellOfMacro(macro);
  if (!lc) return none_;
  auto it = eq_.find(lc->eqKey);
  return it == eq_.end() ? none_ : it->second;
}

void Resizer::prepare(const RszOptions& o) {
  full_ = false;
  slewKeep_ = 1 - o.slewMargin / 100;
  capKeep_ = 1 - o.capMargin / 100;
  if (!sta_.hasLib()) fail("RSZ", 1, "read a Liberty library first");
  if (!db_.linked) fail("RSZ", 2, "no design is loaded");
  sta_.update();
  bufs_.clear(); holdBufs_.clear(); eq_.clear();
  for (size_t m = 0; m < db_.macros.size(); m++) {
    const LibCell* lc = sta_.cellOfMacro((int)m);
    if (!usable(lc, (int)m)) continue;
    eq_[lc->eqKey].push_back((int)m);
    if (!lc->isBuf) continue;
    Buf b;
    b.macro = (int)m;
    b.lc = lc;
    b.cin = std::max(lc->ports[lc->bufIn].cap[0], lc->ports[lc->bufIn].cap[1]);
    b.area = area((int)m);
    b.maxCap = lc->ports[lc->bufOut].maxCap;
    (specialBuffer(lc->name) ? holdBufs_ : bufs_).push_back(b);
  }
  for (auto& e : eq_) std::sort(e.second.begin(), e.second.end(), [&](int a, int b) { double x = sta_.cellOfMacro(a)->driveRes, y = sta_.cellOfMacro(b)->driveRes; return x != y ? x > y : area(a) < area(b); });
  if (bufs_.empty()) bufs_ = holdBufs_;
  if (bufs_.empty()) fail("RSZ", 3, "the library has no usable buffer");
  std::sort(bufs_.begin(), bufs_.end(), [](const Buf& a, const Buf& b) { return a.area != b.area ? a.area < b.area : a.cin < b.cin; });
  holdBufs_.insert(holdBufs_.end(), bufs_.begin(), bufs_.begin() + std::min<size_t>(2, bufs_.size()));
  // Settled slew of a middle buffer that drives four copies of itself.
  const Buf& mid = bufs_[bufs_.size() / 2];
  double s = 0.05;
  for (int i = 0; i < 6; i++) sta_.cellDelay(*mid.lc, mid.lc->bufOut, s, 4 * mid.cin, &s);
  slewTyp_ = s;
  double s1 = 0, s2 = 0, d1 = sta_.cellDelay(*mid.lc, mid.lc->bufOut, slewTyp_, 4 * mid.cin, &s1), d2 = sta_.cellDelay(*mid.lc, mid.lc->bufOut, 1.5 * slewTyp_, 4 * mid.cin, &s2);
  slewGain_ = std::max(0.02, std::min(0.5, (d2 - d1) / (0.5 * slewTyp_)));
  for (auto* v : {&bufs_, &holdBufs_}) for (auto& b : *v) {
    b.load.clear(); b.delay.clear(); b.slew.clear();
    double top = b.maxCap > 0 ? b.maxCap : 100 * b.cin;
    for (int k = 0; k <= 16; k++) {
      double c = top * std::pow(k / 16.0, 1.7), sl;
      b.load.push_back(c);
      b.delay.push_back(sta_.cellDelay(*b.lc, b.lc->bufOut, slewTyp_, c, &sl));
      b.slew.push_back(sl);
    }
  }
  // Best distance of repeaters on a long wire, from delay = d0 + r c L^2 / 2 per stage.
  const WireRc& w = sta_.par.signal;
  double rc = w.r * w.c;
  step_ = rc > 0 ? std::max(5.0, std::sqrt(2 * d1 / rc) / 3) * db_.tech.dbu : 0;
  usedArea_ = 0;
  for (auto& i : db_.insts) if (!i.dead && db_.mac(i).isCore() && !db_.mac(i).isFiller()) usedArea_ += area(i.macro);
  log_.clear();
  st_ = Stats();
}

bool Resizer::areaLeft(const RszOptions& o, double extra) {
  double core = db_.toUm2(db_.coreArea());
  double lim = o.maxUtil > 0 ? o.maxUtil / 100 : 0.95;
  if (core <= 0 || usedArea_ + extra <= lim * core) return true;
  full_ = true;
  return false;
}

void Resizer::warnIfFull(const RszOptions& o, bool problemsLeft) {
  if (!full_ || !problemsLeft || !o.verbose) return;
  warn("RSZ", 17, "the cells take %.1f%% of the core, there is no room for more repairs; a larger floorplan would help", 100 * usedArea_ / db_.toUm2(db_.coreArea()));
}

const std::vector<std::vector<int>>& Resizer::commuting(const LibCell* lc) {
  auto it = comm_.find(lc);
  if (it != comm_.end()) return it->second;
  auto& g = comm_[lc];
  std::vector<int> in, out;
  for (size_t p = 0; p < lc->ports.size(); p++) {
    const LibPort& q = lc->ports[p];
    if (q.isPG) continue;
    if (q.dir == PinDir::INPUT) in.push_back((int)p);
    else if (q.dir == PinDir::OUTPUT) out.push_back((int)p);
  }
  if (lc->isSeq() || lc->isICG || in.size() < 2 || in.size() > 8 || out.empty()) return g;
  for (int o : out) if (lc->ports[o].func.empty()) return g;
  std::vector<char> used(in.size(), 0);
  std::vector<int8_t> v(lc->ports.size(), 2);
  auto same = [&](size_t a, size_t b) {
    for (int m = 0; m < 1 << in.size(); m++) {
      int x = m >> a & 1, y = m >> b & 1;
      if (x == y || x) continue;
      for (size_t k = 0; k < in.size(); k++) v[in[k]] = (int8_t)(m >> k & 1);
      for (int o : out) {
        int r = lc->ports[o].func.eval(v);
        std::swap(v[in[a]], v[in[b]]);
        int s = lc->ports[o].func.eval(v);
        std::swap(v[in[a]], v[in[b]]);
        if (r != s) return false;
      }
    }
    return true;
  };
  for (size_t a = 0; a < in.size(); a++) {
    if (used[a]) continue;
    std::vector<int> c = {in[a]};
    for (size_t b = a + 1; b < in.size(); b++) if (!used[b] && same(a, b)) { c.push_back(in[b]); used[b] = 1; }
    if (c.size() > 1) g.push_back(c);
  }
  return g;
}

// ---------------------------------------------------------------- edits

void Resizer::swap(int inst, int macro) {
  int old = db_.insts[inst].macro;
  if (old == macro) return;
  // Keep the centre in place.
  Inst& I = db_.insts[inst];
  int w0 = db_.instW(I);
  if (!db_.swapMacro(inst, macro)) return;
  I.x += (w0 - db_.instW(I)) / 2;
  usedArea_ += area(macro) - area(old);
  sta_.instResized(inst, old);
  Edit e{};
  e.k = Edit::SWAP; e.inst = inst; e.old = old;
  log_.push_back(e);
}

int Resizer::insertBuffer(int net, const std::vector<int>& loads, int macro, Point at, const char* prefix) {
  int b = db_.addInst(db_.uniqueInstName(prefix), macro);
  int nn = db_.addNet(db_.uniqueNetName(std::string(prefix) + "net"), db_.nets[net].use);
  Inst& I = db_.insts[b];
  const Macro& M = db_.macros[macro];
  I.src = Src::TIMING;
  I.stat = PStat::PLACED;
  Rect c = db_.core.w() > 0 ? db_.core : db_.die;
  I.x = std::max(c.lx, std::min(c.hx - M.w, at.x - M.w / 2));
  I.y = std::max(c.ly, std::min(c.hy - M.h, at.y - M.h / 2));
  const LibCell* lc = sta_.cellOfMacro(macro);
  Edit e{};
  e.k = Edit::BUFFER; e.inst = b; e.net = net; e.newNet = nn; e.loads = loads;
  for (int p : loads) { db_.disconnect(p); db_.connect(p, nn); }
  // An output port keeps the net that carries its name.
  for (int p : loads) if (db_.pins[p].inst < 0 && db_.pinName(p) == db_.nets[net].name) { db_.swapNetNames(net, nn); e.p = 1; break; }
  db_.connect(sta_.pinOfPort(b, lc->bufIn), net);
  db_.connect(sta_.pinOfPort(b, lc->bufOut), nn);
  usedArea_ += area(macro);
  sta_.netlistEdited({net, nn}, {b});
  log_.push_back(e);
  return b;
}

void Resizer::swapPins(int p, int q) {
  int a = db_.pins[p].net, b = db_.pins[q].net;
  db_.disconnect(p);
  db_.disconnect(q);
  db_.connect(p, b);
  db_.connect(q, a);
  sta_.netlistEdited({a, b}, {});
  Edit e{};
  e.k = Edit::PINS; e.p = p; e.q = q;
  log_.push_back(e);
}

void Resizer::undo(size_t mark) {
  while (log_.size() > mark) {
    Edit e = log_.back();
    log_.pop_back();
    size_t keep = log_.size();
    if (e.k == Edit::SWAP) swap(e.inst, e.old);
    else if (e.k == Edit::PINS) swapPins(e.p, e.q);
    else {
      for (int p : e.loads) { db_.disconnect(p); db_.connect(p, e.net); }
      if (e.p) db_.swapNetNames(e.net, e.newNet);
      usedArea_ -= area(db_.insts[e.inst].macro);
      db_.deleteInst(e.inst);
      db_.deleteNet(e.newNet);
      sta_.netlistEdited({e.net}, {e.inst});
    }
    log_.resize(keep);
  }
}

// ---------------------------------------------------------------- slew, load, fanout, length

int Resizer::repairDesign(const RszOptions& o) {
  Timer tm;
  prepare(o);
  if (!db_.hasPlacement()) fail("RSZ", 4, "repair_design needs placed cells");
  const double sm = 1 - o.slewMargin / 100, cm = 1 - o.capMargin / 100;
  int changed = 0, left = 0, first = -1;
  auto length = [&](int n) {
    const RcTree& t = sta_.par.tree(n);
    double c = sta_.par.wireOf(n).c;
    return c > 0 ? t.wireCap() / c : 0;
  };
  auto violates = [&](int n) {
    const Net& N = db_.nets[n];
    if (N.dead || isPG(N.use) || N.use == Use::TIEOFF || N.dontTouch || N.pins.size() < 2) return false;
    int d = db_.netDriver(n);
    if (d < 0 || sta_.isClockPin(d)) return false;
    if ((double)(N.pins.size() - 1) > sta_.fanoutLimit(d)) return true;
    if (sta_.netCap(n) > sta_.capLimit(d) * cm) return true;
    for (int p : N.pins) if (sta_.pinSlew(p) > sta_.slewLimit(p) * sm) return true;
    return o.maxWire > 0 && length(n) > o.maxWire;
  };
  for (int pass = 0; pass < 4; pass++) {
    sta_.update();
    std::vector<std::pair<int, int>> q;
    for (size_t n = 0; n < db_.nets.size(); n++) if (violates((int)n)) q.emplace_back(-sta_.level(db_.netDriver((int)n)), (int)n);
    if (first < 0) first = (int)q.size();
    left = (int)q.size();
    if (q.empty()) break;
    std::sort(q.begin(), q.end());  // from the ends of the paths towards their starts
    int now = 0;
    for (auto& e : q) {
      int n = e.second;
      if (!violates(n)) continue;
      RszOptions t = o;
      t.slewMargin += 5 * pass;  // the estimate was too bright the last time
      t.capMargin += 5 * pass;
      t.maxWire *= 1 - 0.05 * pass;
      Plan p = plan(n, DRV, t, true);
      if (!p.ok || !areaLeft(o, p.area)) continue;
      size_t mark = log_.size();
      int b = apply(n, p, "rep");
      if (log_.size() == mark) continue;
      st_.buffers += b;
      st_.resized += log_[mark].k == Edit::SWAP;
      now++;
    }
    changed += now;
    if (now == 0) break;
  }
  sta_.update();
  if (o.verbose) info("RSZ", 10, "repair_design: %d nets violated limits, inserted %d buffers, resized %d drivers, %d nets left, %.1fs", first, st_.buffers, st_.resized, left, tm.sec());
  warnIfFull(o, left > 0);
  metric("rsz_design_buffers", st_.buffers);
  metric("rsz_design_left", left);
  commit();
  return changed;
}

int Resizer::insertTieCells(const std::string& hi, const std::string& lo) {
  auto find = [&](const std::string& s, int& macro, int& term) {
    size_t k = s.rfind('/');
    std::string c = s.substr(0, k);
    k = c.rfind('/');  // library/cell/pin
    if (k != std::string::npos) c = c.substr(k + 1);
    macro = db_.findMacro(c);
    if (macro < 0) fail("RSZ", 5, "tie cell %s is not in the library", c.c_str());
    term = s.rfind('/') == std::string::npos ? -1 : db_.macros[macro].findTerm(s.substr(s.rfind('/') + 1));
    if (term < 0) for (size_t t = 0; t < db_.macros[macro].terms.size(); t++) if (db_.macros[macro].terms[t].dir == PinDir::OUTPUT) { term = (int)t; break; }
  };
  int made = 0;
  size_t nn = db_.nets.size();
  for (size_t n = 0; n < nn; n++) {
    if (db_.nets[n].dead || db_.nets[n].use != Use::TIEOFF) continue;
    bool one = db_.nets[n].name.rfind("const1", 0) == 0;
    const std::string& s = one ? hi : lo;
    if (s.empty()) continue;
    int macro, term;
    find(s, macro, term);
    std::vector<int> loads = db_.nets[n].pins;
    for (int p : loads) {
      if (db_.isDriver(p)) continue;
      int i = db_.addInst(db_.uniqueInstName(one ? "tiehi" : "tielo"), macro);
      int t = db_.addNet(db_.uniqueNetName(one ? "tiehi_net" : "tielo_net"), Use::SIGNAL);
      Inst& I = db_.insts[i];
      I.src = Src::TIMING;
      if (db_.pinPlaced(p)) {
        Point q = db_.pinLoc(p);
        const Macro& M = db_.macros[macro];
        Rect c = db_.core.w() > 0 ? db_.core : db_.die;
        I.x = std::max(c.lx, std::min(c.hx - M.w, q.x - M.w / 2));
        I.y = std::max(c.ly, std::min(c.hy - M.h, q.y - M.h / 2));
        I.stat = PStat::PLACED;
      }
      db_.disconnect(p);
      db_.connect(p, t);
      db_.connect(db_.insts[i].pins[term], t);
      made++;
    }
    if (db_.nets[n].pins.empty()) db_.deleteNet((int)n);
  }
  sta_.invalidate();
  info("RSZ", 20, "inserted %d tie cells", made);
  return made;
}

}  // namespace hue

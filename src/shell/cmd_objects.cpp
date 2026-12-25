// Object queries: get_*, all_*, get_property.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <regex>
#include <set>

#include "shell/shell.h"
#include "util/log.h"

namespace hue {

static Db& db() { return app().db; }
static Sta& sta() { return app().sta; }

static std::string um(int v) { return strf("%g", db().toUm(v)); }
static std::string rectStr(const Rect& r) { return um(r.lx) + " " + um(r.ly) + " " + um(r.hx) + " " + um(r.hy); }
static const char* dirName(PinDir d) { return d == PinDir::INPUT ? "input" : d == PinDir::OUTPUT ? "output" : "inout"; }

static std::string slackStr(double s) { return s > kUnset / 2 ? "INF" : strf("%.6g", s / sta().timeUnit); }

static bool property(const Obj& o, const std::string& p, std::string& v) {
  if (p == "name" || p == "full_name") { v = objName(o); return true; }
  if (p == "object_class") { static const char* n[] = {"", "port", "pin", "cell", "net", "clock", "lib_cell", "lib_pin", "macro"}; v = n[o.kind]; return true; }
  auto pinProp = [&](int pin) {
    if (p == "slack_max" || p == "setup_slack") v = slackStr(sta().pinSlack(pin, MAX));
    else if (p == "slack_min" || p == "hold_slack") v = slackStr(sta().pinSlack(pin, MIN));
    else if (p == "slack_max_rise" || p == "slack_max_fall") v = slackStr(sta().edgeSlack(pin, p == "slack_max_rise" ? RISE : FALL, MAX));
    else if (p == "slack_min_rise" || p == "slack_min_fall") v = slackStr(sta().edgeSlack(pin, p == "slack_min_rise" ? RISE : FALL, MIN));
    else if (p == "actual_max_transition" || p == "slew" || p == "slew_max") v = strf("%.6g", sta().pinSlew(pin) / sta().timeUnit);
    else if (p == "arrival" || p == "arrival_max") v = slackStr(sta().pinArrival(pin));
    else if (p == "arrival_min") v = slackStr(sta().pinArrival(pin, MIN));
    else if (p == "net" || p == "net_name") v = db().pins[pin].net < 0 ? "" : p == "net" ? "net:" + db().nets[db().pins[pin].net].name : db().nets[db().pins[pin].net].name;
    else if (p == "location") { Point q = db().pinLoc(pin); v = um(q.x) + " " + um(q.y); }
    else if (p == "is_clock_pin") v = sta().isRegClk(pin) ? "1" : "0";
    else if (p == "is_on_clock_network") v = sta().isClockPin(pin) ? "1" : "0";
    else if (p == "clock") { int c = sta().clockOfPin(pin); v = c < 0 ? "" : sta().sdc.clocks[c].name; }
    else if (p == "clock_latency") v = strf("%.6g", sta().clockArrival(pin) / sta().timeUnit);
    else if (p == "pin_capacitance" || p == "capacitance") v = strf("%.6g", std::max(sta().pinCap(pin, RISE), sta().pinCap(pin, FALL)) / sta().capUnit);
    else return false;
    return true;
  };
  switch (o.kind) {
    case Obj::PORT: {
      const Port& q = db().ports[o.id];
      if (p == "direction") v = dirName(q.dir);
      else if (p == "is_placed") v = q.placed ? "1" : "0";
      else if (p == "layer") v = q.layer < 0 ? "" : db().tech.layers[q.layer].name;
      else if (p == "bbox") v = rectStr(q.box);
      else return pinProp(q.pin);
      return true;
    }
    case Obj::PIN: {
      const Pin& q = db().pins[o.id];
      const Macro& m = db().macOf(q.inst);
      if (p == "direction") v = dirName(m.terms[q.term].dir);
      else if (p == "lib_pin_name" || p == "ref_name") v = m.terms[q.term].name;
      else if (p == "cell") v = "cell:" + db().insts[q.inst].name;
      else if (p == "bbox") {
        std::vector<LShape> ps;
        db().pinShapes(o.id, ps);
        Rect r = Rect::empty();
        for (auto& x : ps) r.merge(x.r);
        v = ps.empty() ? "" : rectStr(r);
      } else return pinProp(o.id);
      return true;
    }
    case Obj::CELL: {
      const Inst& i = db().insts[o.id];
      const Macro& m = db().mac(i);
      const LibCell* lc = sta().hasLib() ? sta().cell(o.id) : nullptr;
      if (p == "ref_name" || p == "cell" || p == "lib_cell") v = m.name;
      else if (p == "area") v = strf("%g", db().toUm2((double)m.w * m.h));
      else if (p == "location" || p == "origin") v = um(i.x) + " " + um(i.y);
      else if (p == "bbox") v = rectStr(db().instBox(o.id));
      else if (p == "orientation" || p == "orient") v = orientName(i.o);
      else if (p == "is_placed") v = i.stat != PStat::NONE ? "1" : "0";
      else if (p == "is_fixed") v = i.stat == PStat::FIXED ? "1" : "0";
      else if (p == "dont_touch") v = i.dontTouch ? "1" : "0";
      else if (p == "is_sequential") v = lc && lc->isSeq() ? "1" : "0";
      else if (p == "is_buffer") v = lc && lc->isBuf ? "1" : "0";
      else if (p == "is_inverter") v = lc && lc->isInv ? "1" : "0";
      else if (p == "is_clock_gate" || p == "is_integrated_clock_gating_cell") v = lc && lc->isICG ? "1" : "0";
      else if (p == "is_macro") v = m.isBlock() ? "1" : "0";
      else if (p == "leakage") v = lc ? strf("%.6g", lc->leakage) : "0";
      else if (p == "slack_max" || p == "slack_min") {
        float s = kUnset;
        for (int x : i.pins) if (db().pins[x].net >= 0 && !db().isPGNet(db().pins[x].net)) s = std::min(s, sta().pinSlack(x, p == "slack_max" ? MAX : MIN));
        v = slackStr(s);
      } else return false;
      return true;
    }
    case Obj::NET: {
      const Net& n = db().nets[o.id];
      if (p == "fanout") v = strf("%d", std::max(0, (int)n.pins.size() - 1));
      else if (p == "use") v = useName(n.use);
      else if (p == "num_pins") v = strf("%d", (int)n.pins.size());
      else if (p == "driver") { int d = db().netDriver(o.id); v = d < 0 ? "" : db().pinName(d); }
      else if (p == "hpwl") v = strf("%g", db().toUm(db().hpwl(o.id)));
      else if (p == "route_length") { int64_t s = 0; for (auto& w : n.wires) s += manhattan(w.a, w.b); v = strf("%g", db().toUm(s)); }
      else if (p == "via_count") v = strf("%d", (int)n.vias.size());
      else if (p == "total_capacitance" || p == "capacitance") v = strf("%.6g", sta().netCap(o.id) / sta().capUnit);
      else if (p == "is_clock") v = sta().isClockNet(o.id) ? "1" : "0";
      else if (p == "slack_max") { int d = db().netDriver(o.id); v = d < 0 ? "INF" : slackStr(sta().pinSlack(d, MAX)); }
      else return false;
      return true;
    }
    case Obj::CLOCK: {
      const Clock& c = sta().sdc.clocks[o.id];
      if (p == "period") v = strf("%.6g", c.period / sta().timeUnit);
      else if (p == "waveform") v = strf("%.6g %.6g", c.wave[0] / sta().timeUnit, c.wave[1] / sta().timeUnit);
      else if (p == "is_generated") v = c.generated ? "1" : "0";
      else if (p == "is_propagated") v = c.propagated ? "1" : "0";
      else if (p == "is_virtual") v = c.pins.empty() ? "1" : "0";
      else if (p == "sources") { std::vector<std::string> s; for (int x : c.pins) s.push_back(db().pinName(x)); v = tclMerge(s); }
      else if (p == "latency_min" || p == "latency_max" || p == "skew" || p == "num_sinks") {
        ClockLatency l = clockLatency(sta(), o.id);
        v = p == "num_sinks" ? strf("%d", l.sinks) : strf("%.6g", (p == "skew" ? l.max - l.min : p == "latency_min" ? l.min : l.max) / sta().timeUnit);
      }
      else return false;
      return true;
    }
    case Obj::LIBCELL: {
      const LibCell* lc = sta().findLibCell(o.name);
      int m = db().findMacro(o.name);
      if (p == "area") v = strf("%g", lc ? lc->area : m >= 0 ? db().toUm2((double)db().macros[m].w * db().macros[m].h) : 0);
      else if (p == "width") v = m < 0 ? "0" : um(db().macros[m].w);
      else if (p == "height") v = m < 0 ? "0" : um(db().macros[m].h);
      else if (p == "class") v = m < 0 ? "" : db().macros[m].cls;
      else if (p == "dont_use") v = lc && lc->dontUse ? "1" : "0";
      else if (p == "is_buffer") v = lc && lc->isBuf ? "1" : "0";
      else if (p == "is_inverter") v = lc && lc->isInv ? "1" : "0";
      else if (p == "is_sequential") v = lc && lc->isSeq() ? "1" : "0";
      else if (p == "leakage") v = lc ? strf("%.6g", lc->leakage) : "0";
      else return false;
      return true;
    }
    default: return false;
  }
}

// attr op value [&& ...] [|| ...]
static bool filterOk(const Obj& o, const std::string& expr) {
  auto trim = [](std::string s) {
    size_t a = s.find_first_not_of(" \t\n"), b = s.find_last_not_of(" \t\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
  };
  auto term = [&](std::string t) {
    t = trim(t);
    bool neg = false;
    while (!t.empty() && t[0] == '!' && t.compare(0, 2, "!=")) { neg = !neg; t = trim(t.substr(1)); }
    while (t.size() > 1 && t[0] == '(' && t.back() == ')') t = trim(t.substr(1, t.size() - 2));
    static const char* ops[] = {"==", "!=", "=~", "!~", ">=", "<=", ">", "<"};
    size_t at = std::string::npos;
    std::string op;
    for (auto q : ops) { size_t p = t.find(q); if (p != std::string::npos && (at == std::string::npos || p < at)) { at = p; op = q; } }
    std::string a = trim(at == std::string::npos ? t : t.substr(0, at)), b = at == std::string::npos ? "1" : trim(t.substr(at + op.size())), v;
    if (op.empty()) op = "==";
    if (!a.empty() && a[0] == '@') a = a.substr(1);
    if (b.size() > 1 && (b[0] == '"' || b[0] == '{')) b = b.substr(1, b.size() - 2);
    if (b == "true") b = "1"; else if (b == "false") b = "0";
    if (!property(o, a, v)) throw Error("unknown property \"" + a + "\" in filter");
    char *e1, *e2;
    double x = strtod(v.c_str(), &e1), y = strtod(b.c_str(), &e2);
    bool num = !v.empty() && !b.empty() && !*e1 && !*e2, r;
    if (op == "==") r = num ? x == y : v == b;
    else if (op == "!=") r = num ? x != y : v != b;
    else if (op == "=~") r = globMatch(b, v);
    else if (op == "!~") r = !globMatch(b, v);
    else if (v == "INF") r = op[0] == '>';
    else r = op == ">=" ? x >= y : op == "<=" ? x <= y : op == ">" ? x > y : x < y;
    return r != neg;
  };
  size_t p = 0;
  bool any = false;
  while (p <= expr.size()) {
    size_t q = expr.find("||", p);
    std::string part = expr.substr(p, q == std::string::npos ? std::string::npos : q - p);
    bool all = true;
    size_t s = 0;
    while (s <= part.size()) {
      size_t t = part.find("&&", s);
      if (!term(part.substr(s, t == std::string::npos ? std::string::npos : t - s))) { all = false; break; }
      if (t == std::string::npos) break;
      s = t + 2;
    }
    any |= all;
    if (q == std::string::npos) break;
    p = q + 2;
  }
  return any;
}

static void finish(Args& a, std::vector<Obj> v) {
  std::vector<std::string> r;
  std::string f = a.str("-filter");
  std::set<std::string> seen;
  for (auto& o : v) {
    if (!f.empty() && !filterOk(o, f)) continue;
    std::string t = objToken(o);
    if (seen.insert(t).second) r.push_back(t);
  }
  a.retList(std::move(r));
}

static std::vector<Obj> ofObjects(const std::string& arg, Obj::Kind want) {
  std::vector<Obj> out;
  auto add = [&](Obj::Kind k, int id) { Obj o; o.kind = k; o.id = id; out.push_back(o); };
  auto addPin = [&](int p) {
    if (p < 0) return;
    if (db().pins[p].inst < 0) { if (want == Obj::PORT || want == Obj::PIN) add(Obj::PORT, db().pins[p].term); }
    else if (want == Obj::PIN) add(Obj::PIN, p);
    else if (want == Obj::CELL) add(Obj::CELL, db().pins[p].inst);
  };
  for (auto& o : resolve(arg, "cinpk")) {
    if (o.kind == Obj::NET) for (int p : db().nets[o.id].pins) addPin(p);
    else if (o.kind == Obj::CELL) {
      for (int p : db().insts[o.id].pins) {
        int n = db().pins[p].net;
        if (n >= 0 && db().isPGNet(n)) continue;
        if (want == Obj::PIN) add(Obj::PIN, p);
        else if (want == Obj::NET && n >= 0) add(Obj::NET, n);
      }
      if (want == Obj::LIBCELL) { Obj x; x.kind = Obj::LIBCELL; x.name = db().macOf(o.id).name; out.push_back(x); }
    } else if (o.kind == Obj::PIN || o.kind == Obj::PORT) {
      int p = o.kind == Obj::PIN ? o.id : db().ports[o.id].pin;
      if (want == Obj::NET) { if (db().pins[p].net >= 0) add(Obj::NET, db().pins[p].net); }
      else if (want == Obj::CELL) { if (db().pins[p].inst >= 0) add(Obj::CELL, db().pins[p].inst); }
    } else if (o.kind == Obj::CLOCK && (want == Obj::PIN || want == Obj::PORT)) for (int p : sta().sdc.clocks[o.id].pins) addPin(p);
  }
  return out;
}

static void addGet(const char* name, const char* help, const char* kinds, Obj::Kind want) {
  std::string k = kinds;
  addCmd(name, "objects", help, {"-of_objects", "-filter"}, {"-quiet", "-hierarchical", "-regexp", "-nocase"}, 0, -1, [k, want](Args& a) {
    if (a.has("-of_objects")) { finish(a, ofObjects(a.str("-of_objects"), want)); return; }
    std::vector<Obj> v;
    if (a.flag("-regexp")) {
      std::vector<Obj> all;
      if (k == "i") all = resolve("*/*", k, true); else all = resolve("*", k, true);
      for (auto& p : a.pos) for (auto& s : tclList(p)) { std::regex re(s); for (auto& o : all) if (std::regex_match(objName(o), re)) v.push_back(o); }
    } else if (a.pos.empty()) v = resolve(k == "i" ? "*/*" : "*", k, true);
    else for (auto& p : a.pos) { auto w = resolve(p, k, a.flag("-quiet")); for (auto& o : w) if (o.kind == want) v.push_back(o); }
    finish(a, v);
  });
}

void registerObjects() {
  addGet("get_ports", "find ports", "p", Obj::PORT);
  addGet("get_pins", "find cell pins (cell/pin)", "i", Obj::PIN);
  addGet("get_cells", "find cells", "c", Obj::CELL);
  addGet("get_nets", "find nets", "n", Obj::NET);
  addGet("get_clocks", "find clocks", "k", Obj::CLOCK);
  addCmd("get_lib_cells", "objects", "find library cells", {"-of_objects", "-filter"}, {"-quiet"}, 0, -1, [](Args& a) {
    if (a.has("-of_objects")) { finish(a, ofObjects(a.str("-of_objects"), Obj::LIBCELL)); return; }
    std::vector<Obj> v;
    std::vector<std::string> pats;
    for (auto& p : a.pos) for (auto& s : tclList(p)) pats.push_back(s);
    if (pats.empty()) pats.push_back("*");
    for (auto s : pats) {
      if (s.compare(0, 9, "lib_cell:") == 0) s = s.substr(9);
      size_t sl = s.rfind('/');
      if (sl != std::string::npos) s = s.substr(sl + 1);
      for (auto& m : db().macros) if (globMatch(s, m.name)) { Obj o; o.kind = Obj::LIBCELL; o.name = m.name; v.push_back(o); }
    }
    finish(a, v);
  });
  addCmd("get_lib_pins", "objects", "find library pins (cell/pin)", {"-filter"}, {"-quiet"}, 1, -1, [](Args& a) {
    std::vector<Obj> v;
    for (auto& p : a.pos) for (auto& s : tclList(p)) {
      size_t sl = s.rfind('/');
      if (sl == std::string::npos) continue;
      std::string c = s.substr(0, sl), t = s.substr(sl + 1);
      size_t s2 = c.rfind('/');
      if (s2 != std::string::npos) c = c.substr(s2 + 1);
      for (auto& m : db().macros) if (globMatch(c, m.name)) for (auto& mt : m.terms) if (globMatch(t, mt.name)) { Obj o; o.kind = Obj::LIBPIN; o.name = m.name + "/" + mt.name; v.push_back(o); }
    }
    finish(a, v);
  });
  addCmd("all_inputs", "objects", "all input ports", {}, {"-no_clocks"}, 0, 0, [](Args& a) {
    std::set<int> ck;
    if (a.flag("-no_clocks")) for (auto& c : sta().sdc.clocks) if (!c.dead) ck.insert(c.pins.begin(), c.pins.end());
    std::vector<std::string> r;
    for (auto& p : db().ports) if (!p.dead && !isPG(p.use) && p.dir != PinDir::OUTPUT && !ck.count(p.pin)) r.push_back("port:" + p.name);
    a.retList(r);
  });
  addCmd("all_outputs", "objects", "all output ports", {}, {}, 0, 0, [](Args& a) {
    std::vector<std::string> r;
    for (auto& p : db().ports) if (!p.dead && !isPG(p.use) && p.dir != PinDir::INPUT) r.push_back("port:" + p.name);
    a.retList(r);
  });
  addCmd("all_clocks", "objects", "all clocks", {}, {}, 0, 0, [](Args& a) {
    std::vector<std::string> r;
    for (auto& c : sta().sdc.clocks) if (!c.dead) r.push_back("clock:" + c.name);
    a.retList(r);
  });
  addCmd("all_registers", "objects", "all sequential cells or their pins", {"-clock"}, {"-cells", "-clock_pins", "-data_pins", "-output_pins"}, 0, 0, [](Args& a) {
    std::vector<std::string> r;
    std::vector<int> ck = a.has("-clock") ? resolveClocks(a.str("-clock")) : std::vector<int>();
    for (size_t i = 0; i < db().insts.size(); i++) {
      if (db().insts[i].dead) continue;
      const LibCell* lc = sta().cell((int)i);
      if (!lc || (!lc->isSeq() && !lc->isMacro)) continue;
      if (!ck.empty()) {
        bool ok = false;
        for (int p : db().insts[i].pins) if (sta().isRegClk(p)) ok |= std::count(ck.begin(), ck.end(), sta().clockOfPin(p)) > 0;
        if (!ok) continue;
      }
      bool pinsWanted = a.flag("-clock_pins") || a.flag("-data_pins") || a.flag("-output_pins");
      if (!pinsWanted) { r.push_back("cell:" + db().insts[i].name); continue; }
      for (int p : db().insts[i].pins) {
        const LibPort* lp = sta().port(p);
        if (!lp || lp->isPG) continue;
        bool c = sta().isRegClk(p);
        if ((a.flag("-clock_pins") && c) || (a.flag("-output_pins") && lp->dir == PinDir::OUTPUT) || (a.flag("-data_pins") && lp->dir == PinDir::INPUT && !c)) r.push_back("pin:" + db().pinName(p));
      }
    }
    a.retList(r);
  });
  auto fan = [](Args& a, bool out) {
    std::vector<int> q = resolvePins(a.str(out ? "-from" : "-to"));
    sta().update();
    std::vector<char> seen(db().pins.size(), 0);
    for (int p : q) seen[p] = 1;
    std::vector<int> res;
    for (size_t k = 0; k < q.size(); k++) {
      int p = q[k];
      const Pin& P = db().pins[p];
      auto push = [&](int x) { if (x >= 0 && !seen[x]) { seen[x] = 1; q.push_back(x); } };
      bool seqStop = false;
      if (db().isDriver(p) == out) { if (P.net >= 0) for (int w : db().nets[P.net].pins) if (db().isDriver(w) != out) push(w); }
      else if (P.inst >= 0) {
        const LibCell* lc = sta().cell(P.inst);
        int pt = sta().portOfPin(p);
        if (lc && pt >= 0)
          for (int ai : out ? lc->arcsFrom[pt] : lc->arcsTo[pt]) {
            const LibArc& r = lc->arcs[ai];
            if (isCheckArc(r.type)) { seqStop = true; continue; }
            if (r.type == ArcType::CLKQ_RISE || r.type == ArcType::CLKQ_FALL || r.type == ArcType::PRESET || r.type == ArcType::CLEAR) { if (!out) { seqStop = true; push(sta().pinOfPort(P.inst, r.from)); } if (out && k) continue; if (!out) continue; }
            push(sta().pinOfPort(P.inst, out ? r.to : r.from));
          }
        for (int ai : lc && pt >= 0 ? lc->arcsTo[pt] : std::vector<int>()) if (isCheckArc(lc->arcs[ai].type)) seqStop = true;
      }
      bool end = P.inst < 0 ? k > 0 : (out ? seqStop && !db().isDriver(p) : sta().isRegClk(p));
      if (!a.flag(out ? "-endpoints_only" : "-startpoints_only") || end) res.push_back(p);
    }
    std::vector<std::string> r;
    std::set<int> cells;
    for (int p : res) {
      if (a.flag("-only_cells")) { if (db().pins[p].inst >= 0 && cells.insert(db().pins[p].inst).second) r.push_back("cell:" + db().insts[db().pins[p].inst].name); }
      else r.push_back((db().pins[p].inst < 0 ? "port:" : "pin:") + db().pinName(p));
    }
    a.retList(r);
  };
  addCmd("all_fanout", "objects", "pins reached from the given pins", {"-from"}, {"-endpoints_only", "-only_cells", "-flat"}, 0, 0, [fan](Args& a) { fan(a, true); });
  addCmd("all_fanin", "objects", "pins that reach the given pins", {"-to"}, {"-startpoints_only", "-only_cells", "-flat"}, 0, 0, [fan](Args& a) { fan(a, false); });
  addCmd("get_property", "objects", "value of an object property", {}, {"-quiet"}, 2, 2, [](Args& a) {
    std::vector<std::string> r;
    auto objs = resolve(a.pos[0], "cinpk");
    if (objs.empty() && !a.flag("-quiet")) throw Error("no object to take \"" + a.pos[1] + "\" from");
    for (auto& o : objs) {
      std::string v;
      if (!property(o, a.pos[1], v)) { if (a.flag("-quiet")) continue; throw Error("object " + objToken(o) + " has no property \"" + a.pos[1] + "\""); }
      r.push_back(v);
    }
    if (r.size() == 1) a.ret(r[0]); else a.retList(r);
  });
  addCmd("get_attribute", "objects", "same as get_property", {}, {"-quiet"}, 2, 2, [](Args& a) {
    std::string r;
    if (!evalScript(tclMerge({"get_property", a.pos[0], a.pos[1]}), r)) throw Error(r);
    a.ret(r);
  });
  addCmd("filter_collection", "objects", "objects that satisfy a filter expression", {}, {}, 2, 2, [](Args& a) {
    std::vector<std::string> r;
    for (auto& o : resolve(a.pos[0], "cinpk")) if (filterOk(o, a.pos[1])) r.push_back(objToken(o));
    a.retList(r);
  });
}

}  // namespace hue

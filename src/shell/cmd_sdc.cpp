// Timing constraints (SDC). Values are converted from library units to internal units here.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#include "shell/shell.h"
#include "util/log.h"

namespace hue {

static Db& db() { return app().db; }
static Sta& sta() { return app().sta; }
static Sdc& sdc() { return app().sta.sdc; }
static double tu() { return sta().timeUnit; }
static double cu() { return sta().capUnit; }

static void logCmd(const Args& a) {
  sdc().log.push_back(tclMerge([&] { std::vector<std::string> v = {a.cmd}; v.insert(v.end(), a.raw.begin(), a.raw.end()); return v; }()));
  sta().invalidate();
}

// Which of [MIN/MAX][rise/fall] the options select; without options all of them.
struct Corners {
  bool on[2][2];
  explicit Corners(const Args& a) {
    const bool mn = a.flag("-min"), mx = a.flag("-max"), r = a.flag("-rise"), f = a.flag("-fall");
    for (int mm = 0; mm < 2; mm++) for (int rf = 0; rf < 2; rf++) on[mm][rf] = (mn == mx || (mm == MAX ? mx : mn)) && (r == f || (rf == RISE ? r : f));
  }
  template <class T> void set(T& to, double v) const { for (int mm = 0; mm < 2; mm++) for (int rf = 0; rf < 2; rf++) if (on[mm][rf]) to[mm][rf] = v; }
  bool all() const { return on[0][0] && on[0][1] && on[1][0] && on[1][1]; }
};
// Something that would change the timing is missing here; said once per kind.
static void unsupported(const std::string& what) {
  static std::set<std::string> told;
  if (told.insert(what).second) warn("SDC", 6, "%s", what.c_str());
}

static std::vector<int> clocksOrAll(Args& a, size_t from) {
  std::vector<int> v;
  if (a.pos.size() <= from) { for (size_t i = 0; i < sdc().clocks.size(); i++) if (!sdc().clocks[i].dead) v.push_back((int)i); return v; }
  for (size_t k = from; k < a.pos.size(); k++)
    for (auto& o : resolve(a.pos[k], "kpi")) {
      if (o.kind == Obj::CLOCK) { v.push_back(o.id); continue; }
      int p = o.kind == Obj::PORT ? db().ports[o.id].pin : o.id;
      for (size_t i = 0; i < sdc().clocks.size(); i++) if (!sdc().clocks[i].dead && std::count(sdc().clocks[i].pins.begin(), sdc().clocks[i].pins.end(), p)) v.push_back((int)i);
    }
  return v;
}

static void addClock(Clock c, bool add) {
  auto& K = sdc().clocks;
  int same = sdc().findClock(c.name);
  if (same >= 0) { K[same] = c; return; }
  if (!add)
    for (auto& k : K) {
      if (k.dead) continue;
      for (int p : c.pins) if (std::count(k.pins.begin(), k.pins.end(), p)) k.dead = true;
    }
  K.push_back(c);
}

static void createClock(Args& a) {
  Clock c;
  if (!a.has("-period")) throw Error("-period is required");
  c.period = a.num("-period", 0) * tu();
  if (c.period <= 0) throw Error("the period must be positive");
  if (!a.pos.empty()) c.pins = resolvePins(a.pos[0]);
  c.name = a.str("-name");
  if (c.name.empty()) {
    if (c.pins.empty()) throw Error("give -name for a virtual clock");
    c.name = db().pinName(c.pins[0]);
  }
  c.wave[0] = 0;
  c.wave[1] = c.period / 2;
  if (a.has("-waveform")) {
    auto w = a.nums("-waveform");
    if (w.size() != 2) throw Error("only two-edge waveforms are supported");
    c.wave[0] = w[0] * tu();
    c.wave[1] = w[1] * tu();
  }
  addClock(c, a.flag("-add"));
  logCmd(a);
}

static void createGenerated(Args& a) {
  Clock c;
  c.generated = true;
  if (a.pos.empty()) throw Error("give the pin or port of the generated clock");
  c.pins = resolvePins(a.pos[0]);
  c.name = a.str("-name", c.pins.empty() ? "" : db().pinName(c.pins[0]));
  auto src = resolvePins(a.str("-source"));
  if (src.empty()) throw Error("-source is required");
  c.masterPin = src[0];
  if (a.has("-master_clock")) { auto m = resolveClocks(a.str("-master_clock")); if (!m.empty()) c.master = m[0]; }
  if (c.master < 0) {
    for (size_t i = 0; i < sdc().clocks.size(); i++) if (!sdc().clocks[i].dead && std::count(sdc().clocks[i].pins.begin(), sdc().clocks[i].pins.end(), src[0])) c.master = (int)i;
    if (c.master < 0) {
      sta().update();
      c.master = sta().clockOfPin(src[0]);
      if (c.master < 0 && db().pins[src[0]].net >= 0) { int d = db().netDriver(db().pins[src[0]].net); if (d >= 0) c.master = sta().clockOfPin(d); }
    }
    if (c.master < 0) throw Error("no master clock reaches " + db().pinName(src[0]));
  }
  const Clock& m = sdc().clocks[c.master];
  c.divideBy = a.integer("-divide_by", 1);
  c.multiplyBy = a.integer("-multiply_by", 1);
  c.invert = a.flag("-invert");
  c.propagated = m.propagated;
  if (a.has("-edges")) {
    auto e = a.nums("-edges");
    if (e.size() != 3) throw Error("-edges needs three edges");
    auto t = [&](double k) { int i = (int)k - 1; return (i / 2) * m.period + m.wave[i % 2]; };
    c.wave[0] = t(e[0]); c.wave[1] = t(e[1]);
    c.period = t(e[2]) - t(e[0]);
    for (double x : e) c.edges.push_back((int)x);
  } else {
    double f = (double)c.divideBy / c.multiplyBy;
    c.period = m.period * f;
    double duty = a.num("-duty_cycle", -1);
    c.wave[0] = m.wave[0];
    c.wave[1] = duty > 0 ? m.wave[0] + c.period * duty / 100 : c.divideBy > 1 ? m.wave[0] + c.period / 2 : m.wave[0] + (m.wave[1] - m.wave[0]) * f;
  }
  if (c.invert) { double r = c.wave[0]; c.wave[0] = c.wave[1]; c.wave[1] = r + c.period; }
  if (c.wave[0] >= c.period) { c.wave[0] -= c.period; c.wave[1] -= c.period; }
  addClock(c, a.flag("-add"));
  logCmd(a);
}

static void ioDelay(Args& a, std::vector<IoDelay>& v) {
  double val = toNum(a.pos[0], "delay") * tu();
  std::vector<int> pins;
  const PinDir wrong = &v == &sdc().inDelays ? PinDir::OUTPUT : PinDir::INPUT;
  for (int p : resolvePins(a.pos.size() > 1 ? a.pos[1] : "")) {
    if (db().pins[p].inst < 0 && db().ports[db().pins[p].term].dir == wrong) warn("SDC", 7, "%s: left out for the %s port %s", a.cmd.c_str(), wrong == PinDir::INPUT ? "input" : "output", db().pinName(p).c_str());
    else pins.push_back(p);
  }
  IoDelay key;
  key.clockFall = a.flag("-clock_fall");
  if (a.has("-clock")) { auto c = resolveClocks(a.str("-clock")); if (c.empty()) return; key.clock = c[0]; }
  key.noSource = a.flag("-source_latency_included");
  key.noNetwork = a.flag("-network_latency_included");
  if (a.has("-reference_pin")) {
    auto r = resolvePins(a.str("-reference_pin"));
    if (r.size() != 1) throw Error(strf("-reference_pin takes one pin or port, got %d", (int)r.size()));
    if (key.noSource || key.noNetwork) throw Error("-reference_pin and the -..._latency_included options exclude each other");
    key.refPin = r[0];
  }
  const Corners on(a);
  auto same = [&](const IoDelay& x) { return x.clock == key.clock && x.clockFall == key.clockFall && x.refPin == key.refPin; };
  for (int p : pins) {
    if (!a.flag("-add_delay")) v.erase(std::remove_if(v.begin(), v.end(), [&](const IoDelay& x) { return x.pin == p && !same(x); }), v.end());
    IoDelay* d = nullptr;
    for (auto& x : v) if (x.pin == p && same(x)) d = &x;
    if (!d) { v.push_back(key); d = &v.back(); d->pin = p; }
    d->noSource = key.noSource;
    d->noNetwork = key.noNetwork;
    on.set(d->v, val);
    for (int mm = 0; mm < 2; mm++) d->has[mm] |= on.on[mm][0] || on.on[mm][1];
  }
  logCmd(a);
}

static void toPointSet(const std::string& arg, PointSet& s, bool from) {
  for (auto& o : resolve(arg, "kcpi")) {
    if (o.kind == Obj::CLOCK) s.clocks.insert(o.id);
    else if (o.kind == Obj::PORT) s.pins.insert(db().ports[o.id].pin);
    else if (o.kind == Obj::PIN) s.pins.insert(o.id);
    else if (o.kind == Obj::CELL) {
      // Clock pins launch, data pins capture.
      for (int p : db().insts[o.id].pins) {
        const LibPort* lp = sta().port(p);
        if (!lp || lp->isPG || lp->dir != PinDir::INPUT) continue;
        if (sta().isRegClk(p) == from) s.pins.insert(p);
      }
    }
  }
}

static bool exceptionPoints(Args& a, PathException& e) {
  auto edge = [](const char* k) { return k[1] == 'r' ? RISE : k[1] == 'f' && k[2] == 'a' ? FALL : -1; };
  for (const char* k : {"-from", "-rise_from", "-fall_from"}) if (a.has(k)) { e.hasFrom = true; e.fromRf = edge(k); toPointSet(a.str(k), e.from, true); if (e.from.empty()) return false; }
  // A register output as a start point stands for its clock pin.
  std::vector<int> q;
  for (int p : e.from.pins) if (db().pins[p].inst >= 0 && db().isDriver(p)) q.push_back(p);
  for (int p : q) {
    const LibCell* lc = sta().cell(db().pins[p].inst);
    int pt = lc ? sta().portOfPin(p) : -1;
    if (pt < 0) continue;
    for (int ai : lc->arcsTo[pt]) if (lc->arcs[ai].type == ArcType::CLKQ_RISE || lc->arcs[ai].type == ArcType::CLKQ_FALL) { e.from.pins.erase(p); e.from.pins.insert(sta().pinOfPort(db().pins[p].inst, lc->arcs[ai].from)); }
  }
  for (const char* k : {"-to", "-rise_to", "-fall_to"}) if (a.has(k)) { e.hasTo = true; e.toRf = edge(k); toPointSet(a.str(k), e.to, false); if (e.to.empty()) return false; }
  if (a.flag("-rise") != a.flag("-fall")) e.endRf = a.flag("-rise") ? RISE : FALL;
  for (const char* k : {"-through", "-rise_through", "-fall_through"})
    for (auto& t : a.all(k)) {
      ThruSet s;
      s.rf = edge(k);
      for (auto& o : resolve(t, "pinc")) {
        if (o.kind == Obj::PORT) s.pins.insert(db().ports[o.id].pin);
        else if (o.kind == Obj::PIN) s.pins.insert(o.id);
        else if (o.kind == Obj::NET) { int d = db().netDriver(o.id); if (d >= 0) s.pins.insert(d); }
        else if (o.kind == Obj::CELL) { for (int p : db().insts[o.id].pins) if (db().isDriver(p)) s.pins.insert(p); }
      }
      if (s.pins.empty()) return false;
      e.thru.push_back(s);
    }
  return true;
}

static bool wholeDesign(const std::string& o) { return o == db().design || o == "design:" + db().design; }

static void addException(Args& a, PathException e) {
  if (!exceptionPoints(a, e)) { warn("SDC", 2, "%s ignored: an object list is empty", a.cmd.c_str()); return; }
  sdc().exceptions.push_back(std::move(e));
  logCmd(a);
}

static const std::vector<const char*> kPathKeys = {"-from", "-rise_from", "-fall_from", "-to", "-rise_to", "-fall_to", "-through", "-rise_through", "-fall_through", "-comment"};

static std::vector<const char*> withKeys(std::vector<const char*> v) { v.insert(v.end(), kPathKeys.begin(), kPathKeys.end()); return v; }

void registerSdc() {
  const char* G = "constraints";
  addCmd("read_sdc", G, "read timing constraints", {}, {"-echo"}, 1, 1, [](Args& a) {
    if (!db().linked) throw Error("link a design first");
    if (!sta().hasLib()) throw Error("read a Liberty library first");
    std::string r;
    size_t n = sdc().log.size();
    if (!evalScript(tclMerge({"source", a.pos[0]}), r)) throw Error(r);
    info("SDC", 1, "%s: %d constraints, %d clocks", a.pos[0].substr(a.pos[0].rfind('/') + 1).c_str(), (int)(sdc().log.size() - n), (int)sdc().clocks.size());
  });
  addCmd("write_sdc", G, "write the constraints that are in effect", {}, {}, 1, 1, [](Args& a) {
    FILE* f = fopen(a.pos[0].c_str(), "w");
    if (!f) throw Error("cannot write " + a.pos[0]);
    fprintf(f, "# written by HuePnR\ncurrent_design %s\n", db().design.c_str());
    auto conv = [&](const std::string& w) -> std::string {
      static const std::pair<const char*, const char*> k[] = {{"port:", "get_ports"}, {"pin:", "get_pins"}, {"cell:", "get_cells"}, {"net:", "get_nets"}, {"clock:", "get_clocks"}, {"lib_cell:", "get_lib_cells"}};
      std::vector<std::string> items;
      try { items = tclList(w); } catch (const Error&) { return ""; }
      std::vector<std::pair<std::string, std::vector<std::string>>> g;
      for (auto& it : items) {
        bool ok = false;
        for (auto& p : k)
          if (it.compare(0, strlen(p.first), p.first) == 0) {
            if (g.empty() || g.back().first != p.second) g.emplace_back(p.second, std::vector<std::string>());
            g.back().second.push_back(it.substr(strlen(p.first)));
            ok = true;
            break;
          }
        if (!ok) return "";
      }
      if (g.empty()) return "";
      std::string s;
      for (auto& x : g) s += (s.empty() ? "[" : " [") + x.first + " {" + tclMerge(x.second) + "}]";
      return g.size() > 1 ? "[concat " + s + "]" : s;
    };
    for (auto& c : sdc().log) {
      std::string l;
      for (auto& w : tclList(c)) { std::string v = conv(w); l += (l.empty() ? "" : " ") + (v.empty() ? tclMerge({w}) : v); }
      fprintf(f, "%s\n", l.c_str());
    }
    fclose(f);
  });
  addCmd("create_clock", G, "define a clock", {"-name", "-period", "-waveform", "-comment"}, {"-add"}, 0, 1, createClock);
  addCmd("create_generated_clock", G, "define a clock derived from another clock", {"-name", "-source", "-master_clock", "-divide_by", "-multiply_by", "-edges", "-duty_cycle", "-comment"}, {"-invert", "-add", "-combinational~"}, 1, 1, createGenerated);
  addCmd("set_propagated_clock", G, "use the real clock network delay", {}, {}, 1, -1, [](Args& a) {
    int real = 0, ideal = 0;
    // A virtual clock has no network, its latency stays what the constraints say.
    for (int c : clocksOrAll(a, 0)) { if (sdc().clocks[c].pins.empty()) ideal++; else { sdc().clocks[c].propagated = true; real++; } }
    if (ideal && !real) warn("SDC", 20, "virtual clocks cannot be propagated");
    logCmd(a);
  });
  addCmd("unset_propagated_clock", G, "return to ideal clocks", {}, {}, 1, -1, [](Args& a) { for (int c : clocksOrAll(a, 0)) sdc().clocks[c].propagated = false; logCmd(a); });
  addCmd("set_clock_latency", G, "ideal network or source latency", {"-clock"}, {"-source", "-rise", "-fall", "-min", "-max", "-early", "-late"}, 2, 2, [](Args& a) {
    double v = toNum(a.pos[0], "latency") * tu();
    Corners on(a);
    if (a.flag("-early") != a.flag("-late")) for (int rf = 0; rf < 2; rf++) on.on[a.flag("-early") ? MAX : MIN][rf] = false;
    for (int c : clocksOrAll(a, 1)) on.set(a.flag("-source") ? sdc().clocks[c].srcLatency : sdc().clocks[c].latency, v);
    logCmd(a);
  });
  addCmd("set_clock_uncertainty", G, "clock uncertainty", {"-from", "-to", "-rise_from", "-fall_from", "-rise_to", "-fall_to"}, {"-setup", "-hold", "-rise", "-fall"}, 1, 2, [](Args& a) {
    double v = toNum(a.pos[0], "uncertainty") * tu();
    bool s = a.flag("-setup"), h = a.flag("-hold");
    if (!s && !h) s = h = true;
    std::string from = a.str("-from"), to = a.str("-to");
    for (const char* k : {"-rise_from", "-fall_from"}) if (a.has(k)) from = a.str(k);
    for (const char* k : {"-rise_to", "-fall_to"}) if (a.has(k)) to = a.str(k);
    if (from != a.str("-from") || to != a.str("-to") || a.flag("-rise") != a.flag("-fall")) unsupported("set_clock_uncertainty: the value counts for both clock edges");
    if (!from.empty() || !to.empty()) {
      if (from.empty() || to.empty()) throw Error("give both -from and -to");
      for (int f : resolveClocks(from)) for (int t : resolveClocks(to)) {
        ClockUnc* u = nullptr;
        for (auto& x : sdc().interUnc) if (x.from == f && x.to == t) u = &x;
        if (!u) { sdc().interUnc.emplace_back(); u = &sdc().interUnc.back(); u->from = f; u->to = t; }
        if (s) { u->setup = v; u->hasSetup = true; }
        if (h) { u->hold = v; u->hasHold = true; }
      }
    } else for (int c : clocksOrAll(a, 1)) { if (s) sdc().clocks[c].uncSetup = v; if (h) sdc().clocks[c].uncHold = v; }
    logCmd(a);
  });
  addCmd("set_clock_transition", G, "transition time of ideal clocks", {}, {"-rise", "-fall", "-min", "-max"}, 2, 2, [](Args& a) {
    const Corners on(a);
    for (int c : clocksOrAll(a, 1)) on.set(sdc().clocks[c].slew, toNum(a.pos[0], "transition") * tu());
    logCmd(a);
  });
  addCmd("set_clock_groups", G, "clocks without timing between them", {"-group", "-name", "-comment"}, {"-asynchronous", "-logically_exclusive", "-physically_exclusive", "-allow_paths~"}, 0, 0, [](Args& a) {
    std::vector<std::vector<int>> g;
    for (auto& s : a.all("-group")) g.push_back(resolveClocks(s));
    if (g.size() == 1) {
      std::vector<int> rest;
      for (size_t i = 0; i < sdc().clocks.size(); i++) if (!sdc().clocks[i].dead && !std::count(g[0].begin(), g[0].end(), (int)i)) rest.push_back((int)i);
      g.push_back(rest);
    }
    for (size_t i = 0; i < g.size(); i++) for (size_t j = 0; j < g.size(); j++) if (i != j) for (int x : g[i]) for (int y : g[j]) sdc().falseClockPairs.insert({x, y});
    logCmd(a);
  });
  addCmd("set_input_delay", G, "external delay before an input port", {"-clock", "-reference_pin"}, {"-clock_fall", "-rise", "-fall", "-min", "-max", "-add_delay", "-network_latency_included", "-source_latency_included"}, 2, 2, [](Args& a) { ioDelay(a, sdc().inDelays); });
  addCmd("set_output_delay", G, "external delay after an output port", {"-clock", "-reference_pin"}, {"-clock_fall", "-rise", "-fall", "-min", "-max", "-add_delay", "-network_latency_included", "-source_latency_included"}, 2, 2, [](Args& a) { ioDelay(a, sdc().outDelays); });
  addCmd("set_load", G, "external load on ports", {}, {"-pin_load", "-wire_load", "-min", "-max", "-rise", "-fall", "-subtract_pin_load~"}, 2, 2, [](Args& a) {
    // One load per port is enough for the late side; a smaller value for the early side is left out.
    const Corners on(a);
    double v = toNum(a.pos[0], "load") * cu();
    for (int p : resolvePins(a.pos[1], "p")) {
      auto it = sdc().portLoad.find(p);
      if (on.all() || it == sdc().portLoad.end() || v > it->second) sdc().portLoad[p] = v;
      if (it != sdc().portLoad.end() && !on.all() && v != sdc().portLoad[p]) unsupported("set_load: every port has one load, the largest of the -min, -max, -rise and -fall values");
    }
    logCmd(a);
  });
  addCmd("set_input_transition", G, "transition time at input ports", {}, {"-rise", "-fall", "-min", "-max"}, 2, 2, [](Args& a) {
    const Corners on(a);
    for (int p : resolvePins(a.pos[1], "p")) on.set(sdc().portSlew[p], toNum(a.pos[0], "transition") * tu());
    logCmd(a);
  });
  addCmd("set_drive", G, "drive resistance of input ports", {}, {"-rise", "-fall", "-min", "-max"}, 2, 2, [](Args& a) {
    if (!Corners(a).all()) unsupported("set_drive: the value counts for both edges and for setup and hold");
    for (int p : resolvePins(a.pos[1], "p")) sdc().portRes[p] = toNum(a.pos[0], "resistance") * sta().resUnit;
    logCmd(a);
  });
  addCmd("set_driving_cell", G, "library cell that drives input ports", {"-lib_cell", "-cell", "-library", "-pin", "-from_pin", "-input_transition_rise", "-input_transition_fall", "-multiply_by~"}, {"-no_design_rule~", "-rise", "-fall", "-min", "-max", "-dont_scale"}, 1, 1, [](Args& a) {
    if (!Corners(a).all()) unsupported("set_driving_cell: the cell counts for both edges and for setup and hold");
    Sdc::Drive d;
    d.cell = a.str("-lib_cell", a.str("-cell"));
    size_t c = d.cell.rfind('/');
    if (c != std::string::npos) d.cell = d.cell.substr(c + 1);
    if (d.cell.compare(0, 9, "lib_cell:") == 0) d.cell = d.cell.substr(9);
    if (!sta().findLibCell(d.cell)) throw Error("no library cell named \"" + d.cell + "\"");
    d.fromPort = a.str("-from_pin");
    d.toPort = a.str("-pin");
    d.inSlew[RISE] = a.num("-input_transition_rise", 0) * tu();
    d.inSlew[FALL] = a.num("-input_transition_fall", 0) * tu();
    for (int p : resolvePins(a.pos[0], "p")) sdc().portDrive[p] = d;
    logCmd(a);
  });
  addCmd("set_false_path", G, "paths that need no timing check", withKeys({}), {"-setup", "-hold", "-rise", "-fall", "-reset_path~"}, 0, 0, [](Args& a) {
    PathException e;
    e.type = PathException::FALSE_PATH;
    if (a.flag("-setup") != a.flag("-hold")) { e.setup = a.flag("-setup"); e.hold = a.flag("-hold"); }
    addException(a, e);
  });
  addCmd("set_multicycle_path", G, "paths that may take several cycles", withKeys({}), {"-setup", "-hold", "-start", "-end", "-rise", "-fall", "-reset_path~"}, 1, 1, [](Args& a) {
    PathException e;
    e.type = PathException::MULTICYCLE;
    e.mult = (int)toNum(a.pos[0], "path multiplier");
    bool s = a.flag("-setup"), h = a.flag("-hold");
    e.setup = s || !h;
    e.hold = h || !s;
    e.startClk = a.flag("-start") || (h && !s && !a.flag("-end"));
    addException(a, e);
  });
  addCmd("set_max_delay", G, "maximum delay of paths", withKeys({}), {"-ignore_clock_latency~", "-datapath_only~", "-rise", "-fall"}, 1, 1, [](Args& a) {
    PathException e;
    e.type = PathException::MAX_DELAY;
    e.value = toNum(a.pos[0], "delay") * tu();
    addException(a, e);
  });
  addCmd("set_min_delay", G, "minimum delay of paths", withKeys({}), {"-ignore_clock_latency~", "-rise", "-fall"}, 1, 1, [](Args& a) {
    PathException e;
    e.type = PathException::MIN_DELAY;
    e.value = toNum(a.pos[0], "delay") * tu();
    addException(a, e);
  });
  addCmd("group_path", G, "put paths into a named group", withKeys({"-name", "-weight~", "-critical_range~"}), {"-default"}, 0, 0, [](Args& a) {
    PathException e;
    e.type = PathException::GROUP;
    e.group = a.str("-name", "**default**");
    addException(a, e);
  });
  addCmd("reset_path", G, "remove all path exceptions", withKeys({}), {"-setup", "-hold", "-rise", "-fall"}, 0, 0, [](Args& a) {
    if (a.has("-from") || a.has("-to") || a.has("-through")) throw Error("only a full reset is supported");
    sdc().exceptions.clear();
    logCmd(a);
  });
  addCmd("set_max_transition", G, "transition limit of the design, clocks or pins", {}, {"-clock_path", "-data_path", "-rise", "-fall"}, 1, 2, [](Args& a) {
    double v = toNum(a.pos[0], "transition") * tu();
    const bool net = a.flag("-clock_path"), data = a.flag("-data_path");
    if (a.flag("-rise") != a.flag("-fall")) unsupported("set_max_transition: the limit counts for both edges");
    if (a.pos.size() < 2 || wholeDesign(a.pos[1])) {
      if (net || data) throw Error("-clock_path and -data_path need clocks");
      sdc().maxTran = v;
    } else for (auto& x : resolve(a.pos[1], "kpi")) {
      if (x.kind == Obj::CLOCK) {
        auto& l = sdc().clkMaxTran[x.id];
        if (net || !data) l[0] = v;
        if (data || !net) l[1] = v;
      } else sdc().pinMaxTran[x.kind == Obj::PORT ? db().ports[x.id].pin : x.id] = v;
    }
    logCmd(a);
  });
  addCmd("set_max_capacitance", G, "capacitance limit of the design or of pins", {}, {}, 1, 2, [](Args& a) {
    double v = toNum(a.pos[0], "capacitance") * cu();
    if (a.pos.size() < 2 || wholeDesign(a.pos[1])) sdc().maxCap = v;
    else for (auto& x : resolve(a.pos[1], "pi")) sdc().pinMaxCap[x.kind == Obj::PORT ? db().ports[x.id].pin : x.id] = v;
    logCmd(a);
  });
  addCmd("set_max_fanout", G, "fanout limit of the design or of input ports", {}, {}, 1, 2, [](Args& a) {
    double v = toNum(a.pos[0], "fanout");
    if (a.pos.size() < 2 || wholeDesign(a.pos[1])) sdc().maxFanout = v;
    else for (int p : resolvePins(a.pos[1])) sdc().pinMaxFanout[p] = v;
    logCmd(a);
  });
  addCmd("set_case_analysis", G, "constant logic value at pins", {}, {}, 2, 2, [](Args& a) {
    int v = a.pos[0] == "1" || a.pos[0] == "one" ? 1 : a.pos[0] == "0" || a.pos[0] == "zero" ? 0 : -1;
    if (v < 0) throw Error("only 0 and 1 are supported");
    for (int p : resolvePins(a.pos[1])) sdc().caseValue[p] = v;
    logCmd(a);
  });
  addCmd("set_disable_timing", G, "disable timing arcs", {"-from", "-to"}, {}, 1, 1, [](Args& a) {
    for (auto& o : resolve(a.pos[0], "cpi")) {
      if (o.kind == Obj::PORT) sdc().disabledPins.insert(db().ports[o.id].pin);
      else if (o.kind == Obj::PIN) sdc().disabledPins.insert(o.id);
      else if (o.kind == Obj::CELL) {
        const Macro& m = db().macOf(o.id);
        for (size_t f = 0; f < m.terms.size(); f++)
          for (size_t t = 0; t < m.terms.size(); t++) {
            if (a.has("-from") && m.terms[f].name != a.str("-from")) continue;
            if (a.has("-to") && m.terms[t].name != a.str("-to")) continue;
            if (f != t) sdc().disabledArcs.insert({db().insts[o.id].pins[f], db().insts[o.id].pins[t]});
          }
      }
    }
    logCmd(a);
  });
  addCmd("set_timing_derate", G, "scale delays for on-chip variation", {}, {"-early", "-late", "-cell_delay", "-net_delay", "-cell_check", "-data", "-clock", "-rise", "-fall"}, 1, 2, [](Args& a) {
    double v = toNum(a.pos[0], "derate");
    if (a.flag("-early") == a.flag("-late")) throw Error("give either -early or -late");
    if (a.pos.size() > 1 && !wholeDesign(a.pos[1])) { unsupported("set_timing_derate: only derates of the whole design work, the others are left out"); return; }
    if (a.flag("-rise") != a.flag("-fall")) unsupported("set_timing_derate: the factor counts for both edges");
    if (a.flag("-cell_check")) unsupported("set_timing_derate: setup and hold times are not derated");
    bool c = a.flag("-cell_delay"), n = a.flag("-net_delay"), d = a.flag("-data"), k = a.flag("-clock");
    if (!c && !n) { if (a.flag("-cell_check")) return; c = n = true; }
    if (!d && !k) d = k = true;
    int mm = a.flag("-late") ? MAX : MIN;
    for (int x = 0; x < 2; x++) for (int y = 0; y < 2; y++) if ((x ? n : c) && (y ? k : d)) sdc().derate[mm][x][y] = v;
    logCmd(a);
  });
  addCmd("current_design", G, "name of the design", {}, {}, 0, 1, [](Args& a) {
    if (!a.pos.empty() && a.pos[0] != db().design && a.pos[0] != "design:" + db().design) throw Error("the linked design is " + db().design);
    a.ret(db().design);
  });
  addCmd("set_units", G, "check the units of the constraints", {"-time", "-capacitance", "-resistance", "-voltage", "-current", "-power", "-distance"}, {}, 0, 0, [](Args& a) {
    auto chk = [&](const char* k, double have, double base) {
      if (!a.has(k)) return;
      std::string s = a.str(k);
      char* e;
      double v = strtod(s.c_str(), &e);
      if (e == s.c_str()) v = 1;
      while (*e == ' ') e++;
      double m = *e == 'p' ? 1e-12 : *e == 'n' ? 1e-9 : *e == 'f' ? 1e-15 : *e == 'u' ? 1e-6 : *e == 'k' ? 1e3 : *e == 'm' ? 1e-3 : *e == 'M' ? 1e6 : 1;
      double want = v * m;
      if (std::fabs(want - have * base) > 1e-3 * want) warn("SDC", 3, "set_units %s %s does not match the library unit", k, s.c_str());
    };
    chk("-time", sta().timeUnit, 1e-9);
    chk("-capacitance", sta().capUnit, 1e-12);
    chk("-resistance", sta().resUnit, 1e3);
  });
  addCmd("reset_constraints", G, "forget every constraint", {}, {}, 0, 0, [](Args&) { sdc().clear(); sta().invalidate(); });
  for (const char* n : {"set_clock_sense", "set_sense"})
    addCmd(n, G, "end clocks at pins with -stop_propagation", {"-type", "-clocks", "-pulse"}, {"-stop_propagation", "-positive", "-negative", "-non_unate", "-clock_leaf"}, 1, 1, [](Args& a) {
      if (!a.flag("-stop_propagation") || a.str("-type", "clock") != "clock") { unsupported(a.cmd + ": only -stop_propagation for clocks works, the command is left out"); return; }
      std::set<int> k;
      for (int c : resolveClocks(a.str("-clocks"))) k.insert(c);
      for (auto& o : resolve(a.pos[0], "pic")) {
        std::vector<int> pins;
        if (o.kind == Obj::PORT) pins.push_back(db().ports[o.id].pin);
        else if (o.kind == Obj::PIN) pins.push_back(o.id);
        else if (o.kind == Obj::CELL) { for (int p : db().insts[o.id].pins) if (db().isDriver(p)) pins.push_back(p); }
        for (int p : pins) {
          auto it = sdc().stopClk.find(p);
          if (it == sdc().stopClk.end()) sdc().stopClk[p] = k;
          else if (k.empty()) it->second.clear();
          else if (!it->second.empty()) it->second.insert(k.begin(), k.end());
        }
      }
      logCmd(a);
    });
  // Constraints that other tools need or that have no counterpart here.
  struct Skip { const char* name; const char* why; };
  static const Skip skip[] = {
    {"set_operating_conditions", nullptr}, {"set_wire_load_model", nullptr}, {"set_wire_load_mode", nullptr}, {"set_wire_load_selection_group", nullptr},
    {"set_max_area", nullptr}, {"set_max_dynamic_power", nullptr}, {"set_max_leakage_power", nullptr}, {"set_fix_hold", nullptr}, {"set_hierarchy_separator", nullptr}, {"set_voltage", nullptr},
    {"set_ideal_network", "the nets keep their real delay"}, {"set_ideal_latency", "the pins keep their real delay"}, {"set_ideal_transition", "the pins keep their real transition"},
    {"set_clock_gating_check", "clock gating is checked only where the library cell has setup and hold times"}, {"set_data_check", "data to data checks are not made"},
    {"set_max_time_borrow", "latches do not borrow time"}, {"set_logic_dc", "the pins stay part of the timing paths"}};
  for (auto& k : skip)
    addCmd(k.name, G, k.why ? "not supported, a warning says what happens instead" : "accepted, has no meaning here", {"-max", "-min", "-library", "-name", "-from", "-to", "-rise_from", "-fall_from", "-rise_to", "-fall_to", "-setup", "-hold", "-object_list", "-analysis_type"}, {"-high", "-low", "-rise", "-fall", "-no_propagate"}, 0, -1, [&k](Args&) {
      if (k.why) unsupported(std::string(k.name) + " is not supported: " + k.why);
      else { static std::set<std::string> told; if (told.insert(k.name).second) info("SDC", 4, "%s has no effect in this tool", k.name); }
    });
  addCmd("set_dont_touch", G, "keep cells or nets unchanged", {}, {}, 1, 2, [](Args& a) {
    bool v = a.pos.size() < 2 || a.pos[1] == "1" || a.pos[1] == "true";
    for (auto& o : resolve(a.pos[0], "cn")) if (o.kind == Obj::CELL) db().insts[o.id].dontTouch = v; else if (o.kind == Obj::NET) db().nets[o.id].dontTouch = v;
  });
  auto dontUse = [](Args& a, bool v) {
    int n = 0;
    for (auto& s0 : tclList(a.pos[0])) {
      std::string s = s0.compare(0, 9, "lib_cell:") == 0 ? s0.substr(9) : s0;
      size_t sl = s.rfind('/');
      if (sl != std::string::npos) s = s.substr(sl + 1);
      for (auto& c : sta().corners) for (auto& l : c.libs) for (auto& x : l->cells) if (globMatch(s, x->name)) { x->dontUse = v; n++; }
    }
    if (!n) warn("SDC", 5, "%s matched no library cell", a.pos[0].c_str());
  };
  addCmd("set_dont_use", G, "keep library cells away from the optimizer", {}, {}, 1, 1, [dontUse](Args& a) { dontUse(a, true); });
  addCmd("unset_dont_use", G, "allow library cells again", {}, {}, 1, 1, [dontUse](Args& a) { dontUse(a, false); });
}

}  // namespace hue

// Timing analysis commands.
#include <algorithm>
#include <cmath>
#include <map>

#include "shell/shell.h"
#include "util/log.h"

namespace hue {

static Db& db() { return app().db; }
static Sta& sta() { return app().sta; }

// -from/-through are answered exactly: the point lists become a temporary path group, so the
// propagation keeps the worst arrival of the selected paths apart from all others.
static std::vector<TimingPath> selectPaths(Args& a, int mm, int count, double limit) {
  bool st = false;
  for (const char* k : {"-from", "-rise_from", "-fall_from", "-through", "-rise_through", "-fall_through", "-rise_to", "-fall_to"}) st |= a.has(k);
  std::unordered_set<int> toPins, toClk;
  bool hasTo = false;
  for (const char* k : {"-to"})
    if (a.has(k)) {
      hasTo = true;
      for (auto& o : resolve(a.str(k), "kcpi")) {
        if (o.kind == Obj::CLOCK) toClk.insert(o.id);
        else if (o.kind == Obj::PORT) toPins.insert(db().ports[o.id].pin);
        else if (o.kind == Obj::PIN) toPins.insert(o.id);
        else if (o.kind == Obj::CELL) for (int p : db().insts[o.id].pins) toPins.insert(p);
      }
      if (toPins.empty() && toClk.empty()) return {};
    }
  std::string cls = a.str("-class");
  auto filter = [&](const TimingPath& p) {
    if (hasTo && !toPins.count(p.endPin) && (p.captureEdge < 0 || !toClk.count(p.captureEdge / 2))) return false;
    if (!cls.empty() && sta().pathClass(p) != cls) return false;
    return true;
  };
  if (!st) return sta().findPaths(mm, count, limit, filter);
  PathException e;
  e.type = PathException::GROUP;
  e.group = "__selected__";
  size_t keep = sta().sdc.exceptions.size();
  // Reuse the constraint parser through a group_path command.
  std::vector<std::string> cmd = {"group_path", "-name", e.group};
  for (const char* k : {"-from", "-rise_from", "-fall_from", "-through", "-rise_through", "-fall_through", "-rise_to", "-fall_to"})
    for (auto& v : a.all(k)) { cmd.push_back(k); cmd.push_back(v); }
  std::string r;
  size_t lg = sta().sdc.log.size();
  if (!evalScript(tclMerge(cmd), r)) throw Error(r);
  if (sta().sdc.exceptions.size() == keep) return {};
  std::vector<TimingPath> v;
  try { v = sta().findGroupPaths(mm, count, limit, (int)keep, filter); } catch (...) { sta().sdc.exceptions.resize(keep); sta().sdc.log.resize(lg); sta().invalidate(); throw; }
  sta().sdc.exceptions.resize(keep);
  sta().sdc.log.resize(lg);
  sta().invalidate();
  return v;
}

static void reportChecks(Args& a) {
  std::string pd = a.str("-path_delay", a.str("-delay_type", "max"));
  std::string fmt = a.str("-format", a.str("-path_type", "full"));
  std::set<std::string> fields;
  for (auto& f : a.list("-fields")) fields.insert(f);
  if (a.flag("-nets")) fields.insert("net");
  if (a.flag("-capacitance")) fields.insert("cap");
  if (a.flag("-transition_time")) fields.insert("slew");
  if (a.flag("-input_pins")) fields.insert("input");
  int digits = a.integer("-digits", 4);
  int count = std::max({a.integer("-group_count", 1), a.integer("-endpoint_count", 1), a.integer("-max_paths", 1), a.integer("-group_path_count", 1)});
  double limit = a.has("-slack_max") ? a.num("-slack_max", 0) * sta().timeUnit : a.has("-slack_lesser_than") ? a.num("-slack_lesser_than", 0) * sta().timeUnit : 1e29;
  struct OneCorner {
    ~OneCorner() { sta().pathCorner = -1; }
  } reset;
  if (a.has("-corner")) {
    sta().pathCorner = sta().findCorner(a.str("-corner"));
    if (sta().pathCorner < 0) throw Error("there is no corner " + a.str("-corner"));
  }
  if (fmt == "end" || fmt == "summary") {
    out("%-50s %-50s %10s", "Startpoint", "Endpoint", "Slack");
    out("%s", std::string(112, '-').c_str());
  }
  for (int mm : {MIN, MAX}) {
    if (mm == MIN && pd.find("min") == std::string::npos) continue;
    if (mm == MAX && pd.find("max") == std::string::npos) continue;
    auto v = selectPaths(a, mm, count, limit);
    if (v.empty()) out("No paths found.");
    for (auto& p : v) reportPath(sta(), p, fmt, fields, digits);
  }
}

void registerSta() {
  const char* G = "timing";
  std::vector<const char*> pathKeys = {"-from", "-to", "-through", "-rise_from", "-fall_from", "-rise_to", "-fall_to", "-rise_through", "-fall_through", "-class"};
  auto keys = pathKeys;
  for (const char* k : {"-path_delay", "-delay_type", "-format", "-path_type", "-fields", "-digits", "-group_count", "-endpoint_count", "-group_path_count", "-max_paths", "-slack_max", "-slack_lesser_than", "-corner"}) keys.push_back(k);
  addCmd("report_checks", G, "report the worst timing paths", keys, {"-unconstrained~", "-nets", "-capacitance", "-transition_time", "-input_pins"}, 0, 0, reportChecks);
  addCmd("report_timing", G, "same as report_checks", keys, {"-unconstrained~", "-nets", "-capacitance", "-transition_time", "-input_pins"}, 0, 0, reportChecks);
  auto mmOf = [](Args& a) { return a.flag("-min") || a.flag("-hold") ? MIN : MAX; };
  addCmd("report_wns", G, "worst negative slack", {}, {"-max", "-min", "-setup", "-hold"}, 0, 0, [mmOf](Args& a) { out("wns %s %.4f", mmOf(a) == MAX ? "max" : "min", sta().wns(mmOf(a)) / sta().timeUnit); });
  addCmd("report_tns", G, "total negative slack", {}, {"-max", "-min", "-setup", "-hold"}, 0, 0, [mmOf](Args& a) { out("tns %s %.4f", mmOf(a) == MAX ? "max" : "min", sta().tns(mmOf(a)) / sta().timeUnit); });
  addCmd("report_worst_slack", G, "worst slack, also when positive", {}, {"-max", "-min", "-setup", "-hold"}, 0, 0, [mmOf](Args& a) {
    double s = sta().worstSlack(mmOf(a));
    if (s > kUnset / 2) out("worst slack INF"); else out("worst slack %s %.4f", mmOf(a) == MAX ? "max" : "min", s / sta().timeUnit);
  });
  addCmd("worst_slack", G, "worst slack as a value", {}, {"-max", "-min"}, 0, 0, [mmOf](Args& a) { double s = sta().worstSlack(mmOf(a)); a.ret(s > kUnset / 2 ? std::string("INF") : strf("%.6g", s / sta().timeUnit)); });
  addCmd("total_negative_slack", G, "total negative slack as a value", {}, {"-max", "-min"}, 0, 0, [mmOf](Args& a) { a.ret(sta().tns(mmOf(a)) / sta().timeUnit); });
  addCmd("violating_endpoint_count", G, "number of violating endpoints", {}, {"-max", "-min"}, 0, 0, [mmOf](Args& a) { a.ret(strf("%d", sta().violations(mmOf(a)))); });
  addCmd("report_timing_summary", G, "slack per path class (reg2reg, in2reg, ...)", {}, {"-max", "-min", "-setup", "-hold"}, 0, 0, [mmOf](Args& a) { reportTimingSummary(sta(), mmOf(a)); });
  addCmd("report_check_types", G, "transition, capacitance and fanout violations", {"-max_lines"}, {"-violators", "-max_slew", "-max_capacitance", "-max_fanout"}, 0, 0, [](Args& a) {
    bool s = a.flag("-max_slew"), c = a.flag("-max_capacitance"), f = a.flag("-max_fanout");
    if (!s && !c && !f) s = c = f = true;
    reportCheckTypes(sta(), s, c, f, a.integer("-max_lines", 10));
  });
  addCmd("drv_violations", G, "number of transition, capacitance and fanout violations as a value", {}, {"-max_slew", "-max_capacitance", "-max_fanout"}, 0, 0, [](Args& a) {
    const bool want[3] = {a.flag("-max_slew"), a.flag("-max_capacitance"), a.flag("-max_fanout")}, all = !want[0] && !want[1] && !want[2];
    std::vector<DrvItem> v;
    sta().drvViolations(v);
    a.ret(strf("%d", (int)std::count_if(v.begin(), v.end(), [&](const DrvItem& x) { return all || want[x.kind]; })));
  });
  addCmd("report_clock_skew", G, "latency and skew of every clock", {}, {}, 0, 0, [](Args&) { reportClockSkew(sta()); });
  addCmd("report_clocks", G, "list the clocks", {}, {}, 0, 0, [](Args&) {
    out("%-20s %10s %20s %-6s %s", "Clock", "Period", "Waveform", "Type", "Sources");
    for (auto& c : sta().sdc.clocks) {
      if (c.dead) continue;
      std::string s;
      for (int p : c.pins) s += db().pinName(p) + " ";
      out("%-20s %10.4f %20s %-6s %s", c.name.c_str(), c.period / sta().timeUnit, strf("%.4f %.4f", c.wave[0] / sta().timeUnit, c.wave[1] / sta().timeUnit).c_str(), c.propagated ? "prop" : "ideal", s.c_str());
    }
  });
  addCmd("report_power", G, "power estimate; -activity is the number of toggles per clock cycle at the inputs, -instances lists single cells", {"-activity", "-instances"}, {}, 0, 0, [](Args& a) {
    if (a.has("-activity")) sta().defaultActivity = a.num("-activity", 0.1);
    std::vector<Sta::Power> cells;
    auto r = sta().computePower(&cells);
    out("Power (mW), input activity %.2f", sta().defaultActivity);
    out("%-14s %12s %12s %12s %12s", "Group", "Internal", "Switching", "Leakage", "Total");
    auto row = [&](const char* n, const Sta::Power& p) { out("%-14s %12.4g %12.4g %12.4g %12.4g", n, p.internal, p.switching, p.leakage, p.total()); };
    row("Sequential", r.seq); row("Combinational", r.comb); row("Clock", r.clock); row("Macro", r.macro); row("Total", r.total);
    metric("power_total_mW", r.total.total());
    if (!a.has("-instances")) return;
    auto insts = resolveInsts(a.str("-instances"));
    std::stable_sort(insts.begin(), insts.end(), [&](int x, int y) { return cells[x].total() > cells[y].total(); });
    out("Instance");
    for (int i : insts) row(db().insts[i].name.c_str(), cells[i]);
  });
  addCmd("report_net", G, "connections, load and slew of a net", {}, {}, 1, 1, [](Args& a) {
    sta().update();
    for (int n : resolveNets(a.pos[0])) {
      const Net& N = db().nets[n];
      out("Net %s  (%s, %d pins)", N.name.c_str(), useName(N.use), (int)N.pins.size());
      double pc = 0;
      for (int p : N.pins) pc += std::max(sta().pinCap(p, RISE), sta().pinCap(p, FALL));
      double tc = sta().netCap(n);
      out("  capacitance: total %.5g  wire %.5g  pins %.5g", tc / sta().capUnit, (tc - pc) / sta().capUnit, pc / sta().capUnit);
      out("  hpwl: %g um", db().toUm(db().hpwl(n)));
      for (int p : N.pins) {
        const Pin& P = db().pins[p];
        std::string s = strf("%.4f", sta().pinSlack(p, MAX) / sta().timeUnit);
        if (sta().pinSlack(p, MAX) > kUnset / 2) s = "INF";
        out("  %-6s %-40s %-20s slew %.4f  slack %s", db().isDriver(p) ? "driver" : "load", db().pinName(p).c_str(), P.inst < 0 ? "port" : db().macOf(P.inst).name.c_str(), sta().pinSlew(p) / sta().timeUnit, s.c_str());
      }
    }
  });
  addCmd("report_units", G, "units of the shell", {}, {}, 0, 0, [](Args&) {
    auto u = [](double v, const char* base) { return v == 1 ? strf("1%s", base) : strf("%g %s", v, base); };
    out(" time %s", u(sta().timeUnit, "ns").c_str());
    out(" capacitance %s", u(sta().capUnit, "pF").c_str());
    out(" resistance %s", u(sta().resUnit, "kohm").c_str());
    out(" power 1mW");
    out(" distance 1um");
  });
  addCmd("define_corners", G, "declare analysis corners", {}, {}, 1, -1, [](Args& a) { for (auto& s : a.pos) sta().defineCorner(s); });
  addCmd("set_wire_rc", G, "wire resistance and capacitance used before routing", {"-layer", "-resistance", "-capacitance", "-layers"}, {"-signal", "-clock"}, 0, 0, [](Args& a) {
    WireRc w;
    std::vector<std::string> ls = a.has("-layers") ? a.list("-layers") : a.has("-layer") ? std::vector<std::string>{a.str("-layer")} : std::vector<std::string>();
    if (!ls.empty()) {
      for (auto& s : ls) {
        const Layer& L = db().tech.layers[needLayer(s)];
        w.r += Parasitics::layerR(L, db().tech) / ls.size();
        w.c += Parasitics::layerC(L, db().tech) / ls.size();
      }
    } else {
      w.r = a.num("-resistance", 0) * sta().resUnit;
      w.c = a.num("-capacitance", 0) * sta().capUnit;
    }
    bool s = a.flag("-signal"), c = a.flag("-clock");
    if (!s && !c) s = c = true;
    if (s) { sta().par.signal = w; sta().par.userSignal = true; }
    if (c) { sta().par.clock = w; sta().par.userClock = true; }
    sta().par.invalidateAll();
    sta().invalidate();
  });
  addCmd("set_layer_rc", G, "resistance and capacitance per micron of a layer, or via resistance", {"-layer", "-via", "-resistance", "-capacitance", "-corner~"}, {}, 0, 0, [](Args& a) {
    if (a.has("-via")) { db().tech.layers[needLayer(a.str("-via"))].cutRes = a.num("-resistance", 0) * sta().resUnit * 1e3; for (auto& v : db().tech.vias) if (v.cut == needLayer(a.str("-via"))) v.res = 0; }
    else {
      Layer& L = db().tech.layers[needLayer(a.str("-layer"))];
      if (a.has("-resistance")) L.rPerUm = a.num("-resistance", 0) * sta().resUnit * 1e3;
      if (a.has("-capacitance")) L.cPerUm = a.num("-capacitance", 0) * sta().capUnit;
    }
    sta().par.invalidateAll();
    sta().invalidate();
  });
  addCmd("estimate_parasitics", G, "wire load from placement or global routes", {}, {"-placement", "-global_routing", "-none"}, 0, 0, [](Args& a) {
    Parasitics& P = sta().par;
    if (a.flag("-none")) P.mode = Parasitics::ZERO;
    else if (a.flag("-global_routing")) P.mode = Parasitics::GLOBAL;
    else {
      P.mode = Parasitics::PLACEMENT;
      // Wires in crowded areas have more capacitance.
      int x, y;
      std::vector<float> r;
      if (db().hasPlacement() && !db().tracks.empty()) congestionEstimate(x, y, r); else P.crowd = Crowding();
    }
    P.setDefaultWireRc();
    P.invalidateAll();
    sta().invalidate();
  });
}

}  // namespace hue

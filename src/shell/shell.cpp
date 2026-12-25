#include "shell/shell.h"

#include <tcl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <regex>

#include "util/log.h"

namespace hue {

App& app() {
  static App* a = new App();
  return *a;
}

// ---------------------------------------------------------------- arguments

bool Args::flag(const char* f) const { return has(f); }
bool Args::has(const char* k) const {
  for (auto& p : kv) if (p.first == k) return true;
  return false;
}
std::string Args::str(const char* k, const std::string& def) const {
  const std::string* r = nullptr;
  for (auto& p : kv) if (p.first == k) r = &p.second;
  return r ? *r : def;
}
double Args::num(const char* k, double def) const { return has(k) ? toNum(str(k), std::string(k)) : def; }
int Args::integer(const char* k, int def) const {
  if (!has(k)) return def;
  double v = toNum(str(k), std::string(k));
  if (v != std::floor(v)) throw Error(strf("%s expects an integer, got \"%s\"", k, str(k).c_str()));
  return (int)v;
}
std::vector<std::string> Args::all(const char* k) const {
  std::vector<std::string> v;
  for (auto& p : kv) if (p.first == k) v.push_back(p.second);
  return v;
}
std::vector<std::string> Args::list(const char* k) const { return tclList(str(k)); }
std::vector<double> Args::nums(const char* k) const {
  std::vector<double> v;
  for (auto& s : list(k)) v.push_back(toNum(s, k));
  return v;
}
void Args::ret(double v) { ret(strf("%.6g", v)); }

double toNum(const std::string& s, const std::string& what) {
  char* e = nullptr;
  double v = strtod(s.c_str(), &e);
  while (e && isspace((unsigned char)*e)) e++;
  if (s.empty() || *e) throw Error(strf("%s expects a number, got \"%s\"", what.c_str(), s.c_str()));
  return v;
}

std::vector<std::string> tclList(const std::string& s) {
  int n = 0;
  const char** v = nullptr;
  if (Tcl_SplitList(app().tcl, s.c_str(), &n, &v) != TCL_OK) throw Error(std::string("bad list: ") + Tcl_GetStringResult(app().tcl));
  std::vector<std::string> r(v, v + n);
  Tcl_Free((char*)v);
  return r;
}
std::string tclMerge(const std::vector<std::string>& v) {
  std::vector<const char*> p;
  for (auto& s : v) p.push_back(s.c_str());
  char* m = Tcl_Merge((int)p.size(), p.data());
  std::string r = m;
  Tcl_Free(m);
  return r;
}
bool evalScript(const std::string& script, std::string& result) {
  int rc = Tcl_EvalEx(app().tcl, script.c_str(), (int)script.size(), TCL_EVAL_GLOBAL);
  result = Tcl_GetStringResult(app().tcl);
  return rc == TCL_OK || rc == TCL_RETURN;
}

// ---------------------------------------------------------------- command table

struct Cmd {
  std::string name, group, help;
  std::vector<std::string> keys, flags;
  std::set<std::string> noEffect, told;
  int minPos, maxPos;
  CmdFn fn;
};
static std::map<std::string, Cmd>& table() { static std::map<std::string, Cmd> t; return t; }

// Names of the positional arguments for the usage texts and docs/COMMANDS.md.
static const char* positional(const std::string& cmd) {
  static const std::map<std::string, const char*> t = {
    // files
    {"read_lef", "file"}, {"read_def", "file"}, {"read_guides", "file"}, {"read_lib", "file"}, {"read_liberty", "file"}, {"read_sdc", "file"},
    {"read_spef", "file"}, {"read_verilog", "file"}, {"write_cdl", "file"}, {"write_def", "file"}, {"write_gds", "file"}, {"write_guides", "file"},
    {"write_html", "file"}, {"write_metrics", "file"}, {"write_sdc", "file"}, {"write_spef", "file"}, {"write_verilog", "file"}, {"save_image", "file"},
    {"log_file", "[file]"},
    // netlist
    {"link_design", "top"}, {"current_design", "[name]"}, {"connect_pin", "net pin"}, {"disconnect_pin", "[net] pin"}, {"delete_instance", "instances"},
    {"delete_net", "nets"}, {"make_instance", "name lib_cell"}, {"make_net", "name"}, {"place_inst", "instance x y [orient]"},
    {"replace_cell", "instance lib_cell"}, {"size_cell", "instance lib_cell"},
    // queries
    {"get_cells", "[patterns]"}, {"get_clocks", "[patterns]"}, {"get_lib_cells", "[patterns]"}, {"get_lib_pins", "patterns"}, {"get_nets", "[patterns]"},
    {"get_pins", "[patterns]"}, {"get_ports", "[patterns]"}, {"get_property", "object property"}, {"get_attribute", "object property"},
    {"filter_collection", "objects expression"}, {"report_net", "net"},
    // constraints
    {"create_clock", "[ports]"}, {"create_generated_clock", "pin"}, {"define_corners", "names"}, {"set_case_analysis", "0|1 pins"},
    {"set_clock_latency", "time clocks"}, {"set_clock_sense", "pins"}, {"set_sense", "pins"}, {"set_clock_transition", "time clocks"},
    {"set_clock_uncertainty", "time [clocks]"}, {"set_disable_timing", "cells_or_pins"}, {"set_dont_touch", "cells_or_nets [true|false]"},
    {"set_dont_use", "lib_cells"}, {"unset_dont_use", "lib_cells"}, {"set_drive", "resistance ports"}, {"set_driving_cell", "ports"},
    {"set_input_delay", "time ports"}, {"set_output_delay", "time ports"}, {"set_input_transition", "time ports"}, {"set_load", "capacitance ports"},
    {"set_max_capacitance", "capacitance [pins]"}, {"set_max_fanout", "fanout [ports]"}, {"set_max_transition", "time [clocks_or_pins]"},
    {"set_max_delay", "time"}, {"set_min_delay", "time"}, {"set_multicycle_path", "cycles"}, {"set_propagated_clock", "clocks"},
    {"unset_propagated_clock", "clocks"}, {"set_timing_derate", "factor [current_design]"},
    // physical design
    {"make_tracks", "[layer]"}, {"insert_tiecells", "tie_cell/pin [tie_cell/pin]"}, {"filler_placement", "lib_cells"},
    {"repair_antennas", "diode_cell"}, {"set_global_routing_layer_adjustment", "layer[-layer] share"},
    // shell
    {"help", "[pattern]"}, {"redirect", "[file] script"}, {"set_thread_count", "count"}};
  auto it = t.find(cmd);
  return it == t.end() ? "..." : it->second;
}

static std::string usage(const Cmd& c) {
  std::string s = c.name;
  if (c.maxPos != 0 && !strcmp(positional(c.name), "...")) return s + " ...";  // accepted, but the arguments have no meaning
  for (auto& f : c.flags) if (!c.noEffect.count(f)) s += " [" + f + "]";
  for (auto& k : c.keys) if (!c.noEffect.count(k)) s += " [" + k + " value]";
  if (c.maxPos != 0) s += std::string(" ") + positional(c.name);
  return s;
}

static int dispatch(ClientData cd, Tcl_Interp* ip, int objc, Tcl_Obj* const objv[]) {
  Cmd& c = *(Cmd*)cd;
  try {
    Args a;
    a.cmd = c.name;
    for (int i = 1; i < objc; i++) a.raw.push_back(Tcl_GetString(objv[i]));
    for (size_t i = 0; i < a.raw.size(); i++) {
      const std::string& s = a.raw[i];
      bool isOpt = s.size() > 1 && s[0] == '-' && (isalpha((unsigned char)s[1]) || s[1] == '_');
      if (!isOpt) { a.pos.push_back(s); continue; }
      std::vector<std::pair<std::string, bool>> hit;  // name, takes value
      bool exact = false;
      auto look = [&](const std::vector<std::string>& v, bool val) {
        for (auto& o : v) {
          if (o == s) { hit.clear(); hit.emplace_back(o, val); exact = true; return; }
          if (!exact && o.compare(0, s.size(), s) == 0) hit.emplace_back(o, val);
        }
      };
      look(c.keys, true);
      if (!exact) look(c.flags, false);
      if (hit.empty()) throw Error("unknown option " + s + "\nusage: " + usage(c));
      if (hit.size() > 1) {
        std::string m;
        for (auto& h : hit) m += " " + h.first;
        throw Error("ambiguous option " + s + ":" + m);
      }
      if (hit[0].second) {
        if (i + 1 >= a.raw.size()) throw Error("option " + hit[0].first + " needs a value");
        a.kv.emplace_back(hit[0].first, a.raw[++i]);
      } else a.kv.emplace_back(hit[0].first, "1");
      if (c.noEffect.count(hit[0].first) && c.told.insert(hit[0].first).second) warn("TCL", 2, "%s: %s has no effect in this tool", c.name.c_str(), hit[0].first.c_str());
    }
    if ((int)a.pos.size() < c.minPos || (c.maxPos >= 0 && (int)a.pos.size() > c.maxPos)) throw Error("wrong number of arguments\nusage: " + usage(c));
    c.fn(a);
    if (a.isList) {
      Tcl_Obj* l = Tcl_NewListObj(0, nullptr);
      for (auto& s : a.items) Tcl_ListObjAppendElement(ip, l, Tcl_NewStringObj(s.c_str(), (int)s.size()));
      Tcl_SetObjResult(ip, l);
    } else Tcl_SetObjResult(ip, Tcl_NewStringObj(a.result.c_str(), (int)a.result.size()));
    return TCL_OK;
  } catch (const Error& e) {
    std::string m = e.what();
    if (m.empty() || m[0] != '[') m = c.name + ": " + m;
    Tcl_SetObjResult(ip, Tcl_NewStringObj(m.c_str(), (int)m.size()));
  } catch (const std::bad_alloc&) {
    Tcl_SetObjResult(ip, Tcl_NewStringObj("out of memory", -1));
  } catch (const std::exception& e) {
    std::string m = c.name + ": internal error: " + e.what();
    Tcl_SetObjResult(ip, Tcl_NewStringObj(m.c_str(), (int)m.size()));
  }
  return TCL_ERROR;
}

void addCmd(const char* name, const char* group, const char* help, std::vector<const char*> keys, std::vector<const char*> flags, int minPos, int maxPos, CmdFn fn) {
  Cmd& c = table()[name];
  c.name = name;
  c.group = group;
  c.help = help;
  auto take = [&](const std::vector<const char*>& in, std::vector<std::string>& to) {
    to.clear();
    for (std::string s : in) {
      if (s.back() == '~') { s.pop_back(); c.noEffect.insert(s); }
      to.push_back(s);
    }
  };
  c.noEffect.clear();
  take(keys, c.keys);
  take(flags, c.flags);
  c.minPos = minPos;
  c.maxPos = maxPos;
  c.fn = std::move(fn);
  Tcl_CreateObjCommand(app().tcl, name, dispatch, &c, nullptr);
}

// ---------------------------------------------------------------- objects

static Db& db() { return app().db; }

std::string objName(const Obj& o) {
  switch (o.kind) {
    case Obj::PORT: return db().ports[o.id].name;
    case Obj::PIN: return db().pinName(o.id);
    case Obj::CELL: return db().insts[o.id].name;
    case Obj::NET: return db().nets[o.id].name;
    case Obj::CLOCK: return app().sta.sdc.clocks[o.id].name;
    default: return o.name;
  }
}
std::string objToken(const Obj& o) {
  static const char* pre[] = {"", "port:", "pin:", "cell:", "net:", "clock:", "lib_cell:", "lib_pin:", "macro:"};
  return pre[o.kind] + objName(o);
}

static bool typed(const std::string& s, Obj& o) {
  static const std::pair<const char*, Obj::Kind> pre[] = {{"port:", Obj::PORT},   {"pin:", Obj::PIN},         {"cell:", Obj::CELL},      {"net:", Obj::NET},
                                                          {"clock:", Obj::CLOCK}, {"lib_cell:", Obj::LIBCELL}, {"lib_pin:", Obj::LIBPIN}, {"macro:", Obj::MACRO}};
  for (auto& p : pre) {
    size_t n = strlen(p.first);
    if (s.compare(0, n, p.first)) continue;
    std::string r = s.substr(n);
    int id = -1;
    switch (p.second) {
      case Obj::PORT: id = db().findPort(r); break;
      case Obj::PIN: id = db().findPin(r); break;
      case Obj::CELL: id = db().findInst(r); break;
      case Obj::NET: id = db().findNet(r); break;
      case Obj::CLOCK: id = app().sta.sdc.findClock(r); break;
      default: o.kind = p.second; o.name = r; o.id = 0; return true;
    }
    if (id < 0) return false;
    o.kind = p.second;
    o.id = id;
    return true;
  }
  return false;
}

std::vector<Obj> resolve(const std::string& arg, const std::string& kinds, bool quiet) {
  std::vector<Obj> out;
  if (!db().linked && kinds != "l") { if (quiet) return out; throw Error("no design is linked"); }
  for (auto& s : tclList(arg)) {
    Obj o;
    if (typed(s, o)) { out.push_back(o); continue; }
    if (s.find(' ') != std::string::npos && s.find(':') != std::string::npos) {  // nested list of tokens
      auto v = resolve(s, kinds, quiet);
      out.insert(out.end(), v.begin(), v.end());
      continue;
    }
    size_t before = out.size();
    for (char k : kinds) {
      bool g = hasGlob(s);
      auto add = [&](Obj::Kind kk, int id) { Obj x; x.kind = kk; x.id = id; out.push_back(x); };
      if (k == 'p') {
        if (!g) { int id = db().findPort(s); if (id >= 0) add(Obj::PORT, id); }
        else for (size_t i = 0; i < db().ports.size(); i++) if (!db().ports[i].dead && !isPG(db().ports[i].use) && globMatch(s, db().ports[i].name)) add(Obj::PORT, (int)i);
      } else if (k == 'k') {
        auto& c = app().sta.sdc.clocks;
        for (size_t i = 0; i < c.size(); i++) if (!c[i].dead && globMatch(s, c[i].name)) add(Obj::CLOCK, (int)i);
      } else if (k == 'c') {
        if (!g) { int id = db().findInst(s); if (id >= 0) add(Obj::CELL, id); }
        else for (size_t i = 0; i < db().insts.size(); i++) if (!db().insts[i].dead && globMatch(s, db().insts[i].name)) add(Obj::CELL, (int)i);
      } else if (k == 'n') {
        if (!g) { int id = db().findNet(s); if (id >= 0) add(Obj::NET, id); }
        else for (size_t i = 0; i < db().nets.size(); i++) if (!db().nets[i].dead && globMatch(s, db().nets[i].name)) add(Obj::NET, (int)i);
      } else if (k == 'i') {
        if (!g) { int id = db().findPin(s); if (id >= 0 && db().pins[id].inst >= 0) add(Obj::PIN, id); }
        else {
          size_t sl = s.rfind('/');
          if (sl == std::string::npos) continue;
          std::string ip = s.substr(0, sl), tp = s.substr(sl + 1);
          auto one = [&](int i) {
            const Macro& m = db().macOf(i);
            for (size_t t = 0; t < m.terms.size(); t++) if (!isPG(m.terms[t].use) && globMatch(tp, m.terms[t].name)) add(Obj::PIN, db().insts[i].pins[t]);
          };
          if (!hasGlob(ip)) { int i = db().findInst(ip); if (i >= 0) one(i); }
          else for (size_t i = 0; i < db().insts.size(); i++) if (!db().insts[i].dead && globMatch(ip, db().insts[i].name)) one((int)i);
        }
      }
      if (out.size() > before) break;
    }
    if (out.size() == before && !quiet) {
      size_t c = s.find(':');
      warn("TCL", 1, "object '%s' was not found", c == std::string::npos ? s.c_str() : s.substr(c + 1).c_str());
    }
  }
  return out;
}

std::vector<int> resolvePins(const std::string& arg, const std::string& kinds) {
  std::vector<int> v;
  for (auto& o : resolve(arg, kinds)) {
    if (o.kind == Obj::PORT) v.push_back(db().ports[o.id].pin);
    else if (o.kind == Obj::PIN) v.push_back(o.id);
    else throw Error("expected a port or pin, got " + objToken(o));
  }
  return v;
}
std::vector<int> resolveClocks(const std::string& arg) {
  std::vector<int> v;
  for (auto& o : resolve(arg, "k")) if (o.kind == Obj::CLOCK) v.push_back(o.id); else throw Error("expected a clock, got " + objToken(o));
  return v;
}
std::vector<int> resolveNets(const std::string& arg) {
  std::vector<int> v;
  for (auto& o : resolve(arg, "n")) if (o.kind == Obj::NET) v.push_back(o.id); else throw Error("expected a net, got " + objToken(o));
  return v;
}
std::vector<int> resolveInsts(const std::string& arg) {
  std::vector<int> v;
  for (auto& o : resolve(arg, "c")) if (o.kind == Obj::CELL) v.push_back(o.id); else throw Error("expected a cell, got " + objToken(o));
  return v;
}
int needLayer(const std::string& name) {
  int l = db().tech.findLayer(name);
  if (l < 0) throw Error("no layer named \"" + name + "\"");
  return l;
}

// ---------------------------------------------------------------- built-in helpers

static const char* kInit = R"TCL(
proc get_object_name {objs} {
  set r {}
  foreach o $objs { lappend r [regsub {^(port|pin|cell|net|clock|lib_cell|lib_pin|macro):} $o ""] }
  if {[llength $r] == 1} { return [lindex $r 0] }
  return $r
}
proc get_name {o} { return [get_object_name $o] }
proc get_full_name {o} { return [get_object_name $o] }
proc sizeof_collection {c} { return [llength $c] }
proc foreach_in_collection {var coll body} { uplevel 1 [list foreach $var $coll $body] }
proc index_collection {c i} { return [lindex $c $i] }
proc add_to_collection {args} {
  set r {}
  foreach a $args { if {$a eq "-unique"} continue; foreach x $a { if {[lsearch -exact $r $x] < 0} { lappend r $x } } }
  return $r
}
proc remove_from_collection {a b} {
  set r {}
  foreach x $a { if {[lsearch -exact $b $x] < 0} { lappend r $x } }
  return $r
}
# Commands that the Tcl script library brings, for a static binary on a machine without Tcl.
if {[info commands ::tcl::mathfunc::max] eq ""} {
  proc ::tcl::mathfunc::max {x args} { foreach y $args { if {$y > $x} { set x $y } }; return $x }
  proc ::tcl::mathfunc::min {x args} { foreach y $args { if {$y < $x} { set x $y } }; return $x }
}
if {[info commands ::clock] eq ""} {
  namespace ensemble create -command ::clock -map {
    clicks ::tcl::clock::clicks microseconds ::tcl::clock::microseconds
    milliseconds ::tcl::clock::milliseconds seconds ::tcl::clock::seconds
  }
}
# Constraint files write bus bits without braces, as in [get_ports a[3]] or a[*].
if {[info commands ::unknown] ne ""} { rename ::unknown ::unknown_command } else {
  proc ::unknown_command {args} { return -code error "invalid command name \"[lindex $args 0]\"" }
}
proc ::unknown {args} {
  if {[llength $args] == 1 && [regexp {^(\*|\d+(:\d+)?)$} [lindex $args 0]]} { return "\[[lindex $args 0]\]" }
  return [uplevel 1 [linsert $args 0 ::unknown_command]]
}
)TCL";

void registerAll() {
  addCmd("help", "shell", "list commands, or show the options of the commands that match a pattern", {}, {}, 0, 1, [](Args& a) {
    if (a.pos.empty()) {
      std::map<std::string, std::vector<const Cmd*>> g;
      for (auto& c : table()) g[c.second.group].push_back(&c.second);
      for (auto& x : g) {
        out("%s", x.first.c_str());
        for (auto c : x.second) out("  %-28s %s", c->name.c_str(), c->help.c_str());
      }
      return;
    }
    for (auto& c : table()) {
      if (!globMatch(a.pos[0], c.first)) continue;
      out("%s - %s", c.first.c_str(), c.second.help.c_str());
      out("  usage: %s", usage(c.second).c_str());
      std::string no;
      for (auto& o : c.second.noEffect) no += " " + o;
      if (!no.empty()) out("  accepted without effect:%s", no.c_str());
    }
  });
  addCmd("redirect", "shell", "send the report output of a script to a file or a variable", {"-file", "-variable"}, {"-append", "-tee"}, 1, 2, [](Args& a) {
    std::string file = a.str("-file"), body = a.pos.back(), cap, res;
    if (a.pos.size() == 2) file = a.pos[0];
    pushCapture(&cap);
    bool ok = evalScript(body, res);
    popCapture();
    if (a.flag("-tee")) outRaw(cap);
    if (a.has("-variable")) Tcl_SetVar(app().tcl, a.str("-variable").c_str(), cap.c_str(), TCL_GLOBAL_ONLY);
    else {
      FILE* f = fopen(file.c_str(), a.flag("-append") ? "a" : "w");
      if (!f) throw Error("cannot write " + file);
      fwrite(cap.data(), 1, cap.size(), f);
      fclose(f);
    }
    if (!ok) throw Error(res);
    a.ret(res);
  });
  addCmd("log_file", "shell", "copy all messages to a file", {}, {"-append"}, 0, 1, [](Args& a) { setLogFile(a.pos.empty() ? "" : a.pos[0], a.flag("-append")); });
  addCmd("write_metrics", "shell", "write the collected metrics as JSON", {}, {}, 1, 1, [](Args& a) {
    Sta& sta = app().sta;
    if (app().db.linked && std::any_of(sta.sdc.clocks.begin(), sta.sdc.clocks.end(), [](const Clock& c) { return !c.dead; })) {
      metric("setup_wns", sta.wns(MAX) / sta.timeUnit);
      metric("setup_tns", sta.tns(MAX) / sta.timeUnit);
      metric("hold_wns", sta.wns(MIN) / sta.timeUnit);
      metric("hold_tns", sta.tns(MIN) / sta.timeUnit);
    }
    FILE* f = fopen(a.pos[0].c_str(), "w");
    if (!f) throw Error("cannot write " + a.pos[0]);
    fprintf(f, "{\n");
    size_t i = 0;
    for (auto& m : metrics()) {
      char* e;
      strtod(m.second.c_str(), &e);
      bool num = !m.second.empty() && !*e;
      fprintf(f, "  \"%s\": %s%s%s%s\n", m.first.c_str(), num ? "" : "\"", m.second.c_str(), num ? "" : "\"", ++i < metrics().size() ? "," : "");
    }
    fprintf(f, "}\n");
    fclose(f);
  });
  registerObjects();
  registerIo();
  registerSdc();
  registerSta();
  registerPhys();
  registerRoute();
  registerOpt();
  std::string r;
  if (!evalScript(kInit, r)) throw Error("shell initialisation failed: " + r);
}

}  // namespace hue

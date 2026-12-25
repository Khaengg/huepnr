// Routing commands.
#include "drt/antenna.h"
#include "drt/drt.h"
#include "grt/grt.h"
#include "io/io.h"
#include "shell/shell.h"
#include "util/log.h"

#include <map>
#include <set>

namespace hue {

static Db& db() { return app().db; }
static Sta& sta() { return app().sta; }

GrtOptions& grtOptions() { static GrtOptions o; return o; }

// "met1-met5" or a single layer; "*" is every layer.
static std::pair<int, int> levelRange(const std::string& s) {
  const Tech& T = db().tech;
  if (s == "*") return {1, T.numRouting()};
  if (T.findLayer(s) >= 0) { int l = T.layers[needLayer(s)].level; return {l, l}; }
  size_t d = s.find('-');
  if (d == std::string::npos) needLayer(s);
  int a = T.layers[needLayer(s.substr(0, d))].level, b = T.layers[needLayer(s.substr(d + 1))].level;
  if (a > b) std::swap(a, b);
  return {a, b};
}

bool congestionEstimate(int& nx, int& ny, std::vector<float>& ratio) {
  static GlobalRouter* g = nullptr;
  if (!g) g = new GlobalRouter(db());
  GrtOptions o = grtOptions();
  o.verbose = false;
  o.iterations = 2;
  g->setup(o);
  g->routeAll();
  nx = g->nx();
  ny = g->ny();
  g->routabilityMap(ratio);
  g->usage(sta().par.crowd);
  return true;
}

static void useGlobalParasitics() {
  Parasitics& P = sta().par;
  P.setDefaultWireRc();
  P.builder = [](int net, RcTree& t) { return app().grt.buildRc(net, t, sta().par); };
  app().grt.usage(P.crowd);
  P.mode = Parasitics::GLOBAL;
  P.invalidateAll();
  sta().invalidate();
}

static void useExtracted() {
  Parasitics& P = sta().par;
  P.setDefaultWireRc();
  P.builder = [](int net, RcTree& t) { return app().rcx.tree(net, t); };
  P.mode = Parasitics::EXTRACTED;
  P.invalidateAll();
  sta().invalidate();
}

static void registerExtraction() {
  const char* G = "extraction";
  addCmd("extract_parasitics", G, "extract resistance and capacitance of the detailed routes and use them for timing", {"-ext_model_file", "-corner~", "-corner_cnt~", "-max_res~", "-coupling_threshold~", "-context_depth~", "-cc_model~"}, {"-lef_res~"}, 0, 0, [](Args& a) {
    if (a.has("-ext_model_file")) app().rcx.rules.load(a.str("-ext_model_file"));
    else if (!app().rcx.rules.loaded()) info("RCX", 1, "no rule file: wires get the flat capacitance of their layer");
    if (app().rcx.run(true) == 0) throw Error("there are no detailed routes to extract");
    useExtracted();
  });
  addCmd("write_spef", G, "write extracted parasitics", {}, {}, 1, 1, [](Args& a) { writeSpef(db(), app().rcx, a.pos[0]); });
  addCmd("read_spef", G, "read parasitics and use them for timing", {"-corner~", "-path~", "-coupling_reduction_factor~"}, {"-keep_capacitive_coupling~", "-reduce~", "-increment~", "-min~", "-max~"}, 1, 1, [](Args& a) {
    std::vector<std::pair<int, RcTree>> t;
    readSpef(db(), a.pos[0], t);
    if (t.empty()) throw Error("no net of this design is in the file");
    app().rcx.clear();
    for (auto& x : t) app().rcx.setTree(x.first, std::move(x.second));
    useExtracted();
  });
}

static DrtOptions drtOptions() {
  DrtOptions o;
  const GrtOptions& g = app().grt.ready() ? app().grt.options() : grtOptions();
  o.minLevel = g.minLevel; o.maxLevel = g.maxLevel; o.clkMinLevel = g.clkMinLevel; o.clkMaxLevel = g.clkMaxLevel;
  return o;
}

static void registerAntenna() {
  const char* G = "routing";
  addCmd("check_antennas", G, "compare the metal on every gate with the antenna rules of the LEF", {"-report_file"}, {"-report_violating_nets"}, 0, 0, [](Args& a) {
    auto v = checkAntennas(db());
    if (a.has("-report_file")) writeAntennaReport(db(), v, a.str("-report_file"));
    std::set<int> nets;
    std::map<std::string, int> layers;
    for (auto& x : v) { nets.insert(x.net); layers[db().tech.layers[x.layer].name]++; }
    for (auto& x : layers) out("  %-10s %6d", x.first.c_str(), x.second);
    if (a.flag("-report_violating_nets")) for (int n : nets) out("  %s", db().nets[n].name.c_str());
    info("ANT", 2, "%d antenna violations on %d nets", (int)v.size(), (int)nets.size());
    a.ret(strf("%d", (int)v.size()));
  });
  addCmd("repair_antennas", G, "repair antenna violations with a diode next to the gate, or for long wires with a change to a higher layer near it, and reroute these nets", {"-iterations", "-ratio_margin"}, {}, 1, 1, [](Args& a) {
    AntennaOptions o;
    std::string cell = a.pos[0], pin;
    size_t k = cell.find('/');
    if (k != std::string::npos) { pin = cell.substr(k + 1); cell.resize(k); }
    o.diode = db().findMacro(cell);
    if (o.diode < 0) throw Error("no cell named " + cell);
    const Macro& m = db().macros[o.diode];
    for (size_t t = 0; t < m.terms.size() && o.term < 0; t++) if (!isPG(m.terms[t].use) && (pin.empty() || m.terms[t].name == pin)) o.term = (int)t;
    if (o.term < 0) throw Error("no signal pin " + pin + " on " + cell);
    if (m.terms[o.term].antDiff <= 0) warn("ANT", 6, "%s has no ANTENNADIFFAREA, it will not help", cell.c_str());
    if (!db().hasRoutes()) throw Error("run detailed_route first");
    o.iterations = std::max(1, a.integer("-iterations", 5));
    o.margin = a.num("-ratio_margin", 0) / 100;  // percent, as in OpenROAD
    if (o.margin < 0 || o.margin >= 1) throw Error("-ratio_margin is a percentage below 100");
    o.route = drtOptions();
    a.ret(strf("%d", repairAntennas(db(), o)));
    sta().par.invalidateAll();
    sta().invalidate();
  });
}

void registerRoute() {
  registerExtraction();
  registerAntenna();
  const char* G = "routing";
  addCmd("set_routing_layers", G, "layers for signal and clock nets", {"-signal", "-clock"}, {}, 0, 0, [](Args& a) {
    GrtOptions& o = grtOptions();
    if (a.has("-signal")) { auto r = levelRange(a.str("-signal")); o.minLevel = r.first; o.maxLevel = r.second; }
    if (a.has("-clock")) { auto r = levelRange(a.str("-clock")); o.clkMinLevel = r.first; o.clkMaxLevel = r.second; }
  });
  addCmd("set_global_routing_layer_adjustment", G, "share of the tracks to keep free", {}, {}, 2, 2, [](Args& a) {
    auto r = levelRange(a.pos[0]);
    double v = toNum(a.pos[1], "adjustment");
    if (v < 0 || v > 1) throw Error("the adjustment must be between 0 and 1");
    for (int l = r.first; l <= r.second; l++) db().tech.rl(l).adjust = v;
  });
  addCmd("global_route", G, "plan the nets on a tile grid", {"-guide_file", "-congestion_iterations", "-congestion_report_file~", "-tile_tracks"}, {"-verbose", "-allow_congestion", "-quiet"}, 0, 0, [](Args& a) {
    GrtOptions o = grtOptions();
    o.iterations = std::min(60, a.integer("-congestion_iterations", 25));
    o.tileTracks = std::max(5, a.integer("-tile_tracks", 15));
    o.verbose = !a.flag("-quiet");
    if (!db().hasPlacement()) throw Error("the design has to be placed first");
    GlobalRouter& g = app().grt;
    g.setup(o);
    g.routeAll();
    g.fillGuides();
    if (o.verbose) g.report();
    if (a.has("-guide_file")) writeGuides(db(), a.str("-guide_file"));
    useGlobalParasitics();
  });
  addCmd("detailed_route", G, "route the nets on tracks without rule violations",
         {"-output_drc", "-output_maze~", "-droute_end_iter", "-iterations", "-verbose", "-drc_report_iter_step~", "-or_seed~", "-or_k~", "-bottom_routing_layer", "-top_routing_layer", "-via_in_pin_bottom_layer~", "-via_in_pin_top_layer~", "-repair_pdn_vias~", "-min_access_points~", "-nets"},
         {"-quiet", "-changed", "-no_pin_access~", "-save_guide_updates~", "-clean_patches~"}, 0, 0, [](Args& a) {
    DrtOptions o = drtOptions();
    if (a.has("-bottom_routing_layer")) o.minLevel = levelRange(a.str("-bottom_routing_layer")).first;
    if (a.has("-top_routing_layer")) o.maxLevel = levelRange(a.str("-top_routing_layer")).second;
    if (a.flag("-changed")) {
      o.nets = changedNets(db());
      if (o.nets.empty()) { info("DRT", 14, "all routes fit the placement"); a.ret("0"); return; }
    }
    if (a.has("-nets")) { o.nets = resolveNets(a.str("-nets")); if (o.nets.empty()) throw Error("-nets matches no net"); }
    o.iterations = std::max(1, std::min(100, a.integer("-iterations", a.integer("-droute_end_iter", 64))));
    o.verbose = !a.flag("-quiet");
    DrtResult r = detailedRoute(db(), o);
    if (a.has("-output_drc")) writeDrcReport(db(), checkRoutes(db()), a.str("-output_drc"));
    a.ret(strf("%d", r.violations));
  });
  addCmd("check_drc", G, "check the routes against the rules of the technology LEF", {"-output_file", "-max_lines"}, {}, 0, 0, [](Args& a) {
    auto v = checkRoutes(db());
    if (a.has("-output_file")) writeDrcReport(db(), v, a.str("-output_file"));
    std::map<std::pair<std::string, std::string>, int> c;
    for (auto& x : v) c[{drcKindName(x.kind), db().tech.layers[x.layer].name}]++;
    for (auto& x : c) out("%-16s %-10s %6d", x.first.first.c_str(), x.first.second.c_str(), x.second);
    int lines = a.integer("-max_lines", 0);
    for (size_t i = 0; i < v.size() && (int)i < lines; i++) {
      auto nm = [&](int n) { return n < 0 ? std::string("obstruction") : db().nets[n].name; };
      out("  %-12s %-8s (%.3f %.3f) (%.3f %.3f)  %s  %s", drcKindName(v[i].kind), db().tech.layers[v[i].layer].name.c_str(), db().toUm(v[i].r.lx), db().toUm(v[i].r.ly), db().toUm(v[i].r.hx), db().toUm(v[i].r.hy), nm(v[i].a).c_str(), nm(v[i].b).c_str());
    }
    info("DRT", 12, "%d violations", (int)v.size());
    a.ret(strf("%d", (int)v.size()));
  });
  addCmd("check_routes", G, "look for nets whose pins are not connected", {}, {}, 0, 0, [](Args& a) {
    int c = checkConnectivity(db(), nullptr, true);
    info("DRT", 13, "%d open nets", c);
    a.ret(strf("%d", c));
  });
  addCmd("report_congestion", G, "use of the routing layers; -map_file writes demand and capacity of every tile", {"-map_file"}, {}, 0, 0, [](Args& a) {
    if (!app().grt.ready()) throw Error("run global_route first");
    app().grt.report();
    if (a.has("-map_file")) app().grt.writeMap(a.str("-map_file"));
  });
}

}  // namespace hue

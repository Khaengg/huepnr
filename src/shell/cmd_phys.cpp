// Physical implementation commands.
#include <fstream>
#include <sstream>
#include <cmath>
#include <map>

#include "dpl/dpl.h"
#include "fp/fp.h"
#include "fp/irdrop.h"
#include "gpl/gpl.h"
#include "shell/shell.h"
#include "util/log.h"

namespace hue {

static Db& db() { return app().db; }
static Sta& sta() { return app().sta; }
static PinOptions& pinOpt() { static PinOptions o; return o; }

static int um(double v) { return db().toDbu(v); }
static int umKey(Args& a, const char* k, double def) { return um(a.num(k, def)); }
static int macroOf(const std::string& n) {
  int m = db().findMacro(n.compare(0, 9, "lib_cell:") == 0 ? n.substr(9) : n);
  if (m < 0) throw Error("no library cell named \"" + n + "\"");
  return m;
}
static Rect rectOf(const std::vector<double>& v, const char* what) {
  if (v.size() != 4) throw Error(std::string(what) + " needs four numbers: llx lly urx ury");
  return Rect(um(v[0]), um(v[1]), um(v[2]), um(v[3]));
}
static void changedPlacement() {
  db().placeRev++;
  sta().par.invalidateAll();
  sta().invalidate();
}

// "left:10-50" or "top:*", in um.
static PinRegion boundaryPart(const std::string& s) {
  PinRegion r;
  size_t c = s.find(':');
  std::string e = s.substr(0, c), rg = c == std::string::npos ? "*" : s.substr(c + 1);
  r.edge = e == "bottom" ? 0 : e == "top" ? 1 : e == "left" ? 2 : e == "right" ? 3 : -1;
  if (r.edge < 0) throw Error("the region starts with top, bottom, left or right");
  r.lo = INT32_MIN; r.hi = INT32_MAX;
  size_t d = rg.find('-');
  if (rg != "*") {
    if (d == std::string::npos) throw Error("the region looks like edge:begin-end");
    std::string x = rg.substr(0, d), y = rg.substr(d + 1);
    if (x != "*") r.lo = um(toNum(x, "region"));
    if (y != "*") r.hi = um(toNum(y, "region"));
  }
  return r;
}

static void registerFloorplan() {
  const char* G = "floorplan";
  addCmd("initialize_floorplan", G, "create the die, the core and the rows", {"-die_area", "-core_area", "-utilization", "-aspect_ratio", "-core_space", "-site", "-sites"}, {}, 0, 0, [](Args& a) {
    if (!db().linked) throw Error("link a design first");
    FloorplanOptions o;
    o.site = a.str("-site", a.str("-sites"));
    if (a.has("-die_area")) {
      o.byArea = true;
      o.die = rectOf(a.nums("-die_area"), "-die_area");
      if (a.has("-core_area")) o.core = rectOf(a.nums("-core_area"), "-core_area");
      else { int s = umKey(a, "-core_space", 0); o.core = o.die.bloat(-s); }
    } else {
      if (!a.has("-utilization")) throw Error("give -die_area and -core_area, or -utilization");
      double u = a.num("-utilization", 70);
      o.utilization = u > 1 ? u / 100 : u;
      o.aspect = a.num("-aspect_ratio", 1);
      auto s = a.nums("-core_space");
      if (s.size() == 1) for (int i = 0; i < 4; i++) o.space[i] = um(s[0]);
      else if (s.size() == 4) for (int i = 0; i < 4; i++) o.space[i] = um(s[i]);
      else if (!s.empty()) throw Error("-core_space takes one value or {bottom top left right}");
    }
    initFloorplan(db(), o);
    changedPlacement();
  });
  addCmd("make_tracks", G, "define routing tracks (LEF pitch by default)", {"-x_offset", "-x_pitch", "-y_offset", "-y_pitch"}, {}, 0, 1, [](Args& a) {
    if (a.pos.empty()) { makeAllTracks(db()); return; }
    makeTracks(db(), needLayer(a.pos[0]), umKey(a, "-x_offset", -1), umKey(a, "-x_pitch", -1), umKey(a, "-y_offset", -1), umKey(a, "-y_pitch", -1));
  });
  addCmd("place_macro", G, "fix a macro with its lower left corner at a location, moved by less than a pitch so that its pins meet the tracks", {"-macro_name", "-location", "-orientation"}, {}, 0, 0, [](Args& a) {
    auto v = a.nums("-location");
    Orient o = Orient::N;
    if (v.size() != 2) throw Error("-location takes x and y in um");
    if (a.has("-orientation") && !parseOrient(a.str("-orientation"), o)) throw Error("bad orientation " + a.str("-orientation"));
    auto is = resolveInsts(a.str("-macro_name"));
    if (is.size() != 1) throw Error("-macro_name has to match one instance");
    placeMacro(db(), is[0], Point(db().toDbu(v[0]), db().toDbu(v[1])), o);
    changedPlacement();
  });
  addCmd("cut_rows", G, "remove row parts under macros", {"-halo_width_x", "-halo_width_y"}, {}, 0, 0, [](Args& a) { cutRows(db(), umKey(a, "-halo_width_x", 0), umKey(a, "-halo_width_y", 0)); });
  addCmd("tapcell", G, "place well taps and endcaps", {"-distance", "-tapcell_master", "-endcap_master", "-halo_width_x", "-halo_width_y", "-endcap_cpp~", "-tap_prefix~"}, {}, 0, 0, [](Args& a) {
    TapOptions o;
    o.distance = umKey(a, "-distance", 0);
    if (a.has("-tapcell_master")) o.tapMaster = macroOf(a.str("-tapcell_master"));
    if (a.has("-endcap_master")) o.endcapMaster = macroOf(a.str("-endcap_master"));
    o.haloX = umKey(a, "-halo_width_x", 2);
    o.haloY = umKey(a, "-halo_width_y", 2);
    placeTapcells(db(), o);
    changedPlacement();
  });
  addCmd("create_placement_blockage", G, "keep cells out of an area", {"-region", "-density"}, {"-soft"}, 0, 0, [](Args& a) {
    PlaceBlockage b;
    b.r = rectOf(a.nums("-region"), "-region");
    b.soft = a.flag("-soft");
    b.maxDensity = a.num("-density", 0) / 100;
    db().pblocks.push_back(b);
  });
  addCmd("create_obstruction", G, "keep wires out of an area of a layer", {"-region", "-layer"}, {}, 0, 0, [](Args& a) { db().rblocks.push_back({needLayer(a.str("-layer")), rectOf(a.nums("-region"), "-region")}); });

  addCmd("place_pins", G, "place the IO pins on the die boundary", {"-hor_layers", "-ver_layers", "-min_distance", "-corner_avoidance", "-exclude", "-random_seed~"}, {"-random", "-min_distance_in_tracks", "-annealing~"}, 0, 0, [](Args& a) {
    PinOptions o = pinOpt();
    if (!a.has("-hor_layers") || !a.has("-ver_layers")) throw Error("-hor_layers and -ver_layers are required");
    o.horLayer = needLayer(a.list("-hor_layers")[0]);
    o.verLayer = needLayer(a.list("-ver_layers")[0]);
    if (a.has("-min_distance")) {
      double d = a.num("-min_distance", 2);
      if (a.flag("-min_distance_in_tracks")) o.minTracks = (int)d;
      else o.minTracks = std::max(1, (int)std::ceil(um(d) / (double)std::min(db().tech.layers[o.horLayer].pitch(), db().tech.layers[o.verLayer].pitch())));
    }
    if (a.has("-corner_avoidance")) o.cornerAvoid = umKey(a, "-corner_avoidance", 0);
    for (auto& e : a.all("-exclude")) o.exclude.push_back(boundaryPart(e));
    o.random = a.flag("-random");
    placePins(db(), o);
    changedPlacement();
  });
  addCmd("set_io_pin_constraint", G, "keep pins on a part of the boundary, for example -region left:10-50", {"-pin_names", "-direction", "-region"}, {}, 0, 0, [](Args& a) {
    PinRegion r = boundaryPart(a.str("-region"));
    if (a.has("-pin_names")) { for (auto& o : resolve(a.str("-pin_names"), "p")) r.ports.push_back(o.id); }
    else {
      std::string dr = a.str("-direction");
      for (auto& q : dr) q = (char)tolower(q);
      for (size_t i = 0; i < db().ports.size(); i++) { auto& p = db().ports[i]; if (!p.dead && !isPG(p.use) && ((dr == "input" && p.dir == PinDir::INPUT) || (dr == "output" && p.dir == PinDir::OUTPUT))) r.ports.push_back((int)i); }
    }
    pinOpt().regions.push_back(r);
  });
  addCmd("clear_io_pin_constraints", G, "forget the pin regions", {}, {}, 0, 0, [](Args&) { pinOpt().regions.clear(); });
  addCmd("place_pin", G, "place one pin at a location", {"-pin_name", "-layer", "-location", "-pin_size"}, {"-force_to_die_boundary"}, 0, 0, [](Args& a) {
    auto o = resolve(a.str("-pin_name"), "p");
    auto l = a.nums("-location");
    if (o.size() != 1 || l.size() != 2) throw Error("give one pin and a location {x y}");
    int ly = needLayer(a.str("-layer"));
    auto s = a.nums("-pin_size");
    const Layer& L = db().tech.layers[ly];
    int w = s.size() == 2 ? um(s[0]) : L.width, h = s.size() == 2 ? um(s[1]) : L.width;
    placeOnePin(db(), o[0].id, ly, Point(um(l[0]), um(l[1])), w, h);
    changedPlacement();
  });
}

static void registerPower() {
  const char* G = "power grid";
  addCmd("add_global_connection", G, "connect cell power pins by name", {"-net", "-inst_pattern", "-pin_pattern", "-region~"}, {"-power", "-ground", "-defer_connection"}, 0, 0, [](Args& a) {
    std::string n = a.str("-net");
    int id = db().findNet(n);
    Use u = a.flag("-power") ? Use::POWER : a.flag("-ground") ? Use::GROUND : id >= 0 && isPG(db().nets[id].use) ? db().nets[id].use : (n.find("SS") != std::string::npos || n.find("GND") != std::string::npos ? Use::GROUND : Use::POWER);
    GlobalConnect g;
    g.net = powerNet(db(), n, u);
    g.instStr = a.str("-inst_pattern", ".*");
    g.pinStr = a.str("-pin_pattern");
    try { g.inst = std::regex(g.instStr); g.pin = std::regex(g.pinStr); } catch (const std::regex_error&) { throw Error("bad pattern " + g.pinStr); }
    if (a.flag("-power")) pdn().power = g.net;
    if (a.flag("-ground")) pdn().ground = g.net;
    pdn().gc.push_back(g);
  });
  addCmd("clear_global_connect", G, "forget the connection rules", {}, {}, 0, 0, [](Args&) { pdn().gc.clear(); });
  addCmd("global_connect", G, "apply the connection rules to all cells", {}, {"-force", "-verbose"}, 0, 0, [](Args&) { globalConnect(db(), pdn()); });
  addCmd("set_voltage_domain", G, "name the power and ground nets", {"-name", "-power", "-ground", "-region~", "-secondary_power~"}, {}, 0, 0, [](Args& a) {
    if (a.has("-power")) pdn().power = powerNet(db(), a.str("-power"), Use::POWER);
    if (a.has("-ground")) pdn().ground = powerNet(db(), a.str("-ground"), Use::GROUND);
  });
  addCmd("define_pdn_grid", G, "start a power grid definition", {"-name", "-voltage_domains", "-pins", "-starts_with", "-halo", "-orient~", "-instances~", "-cells~"}, {"-macro", "-default", "-grid_over_boundary~", "-grid_over_pg_pins~", "-existing~", "-bump~"}, 0, 0, [](Args& a) {
    PdnGrid g;
    g.name = a.str("-name", "grid");
    g.macro = a.flag("-macro");
    if (g.macro) warn("PDN", 26, "grid %s: straps over macros are not built, the supply pins of macros connect to the core straps that cross them", g.name.c_str());
    g.startPower = a.str("-starts_with") == "POWER";
    for (auto& l : a.list("-pins")) g.pinLayers.push_back(needLayer(l));
    auto h = a.nums("-halo");
    for (size_t i = 0; i < 4 && !h.empty(); i++) g.halo[i] = um(h[h.size() == 4 ? i : 0]);
    if (PdnGrid* o = pdn().find(g.name)) *o = g; else pdn().grids.push_back(g);
  });
  auto grid = [](Args& a) -> PdnGrid& {
    if (pdn().grids.empty()) throw Error("define_pdn_grid has to come first");
    if (!a.has("-grid")) { for (auto& g : pdn().grids) if (!g.macro) return g; return pdn().grids.back(); }
    PdnGrid* g = pdn().find(a.str("-grid"));
    if (!g) throw Error("no grid named \"" + a.str("-grid") + "\"");
    return *g;
  };
  addCmd("add_pdn_stripe", G, "add stripes or followpins", {"-grid", "-layer", "-width", "-pitch", "-offset", "-spacing", "-starts_with", "-number_of_straps", "-nets~"}, {"-followpins", "-extend_to_core_ring", "-extend_to_boundary", "-snap_to_grid"}, 0, 0, [grid](Args& a) {
    PdnGrid& g = grid(a);
    PdnStripe s;
    s.layer = needLayer(a.str("-layer"));
    s.width = umKey(a, "-width", 0);
    s.pitch = umKey(a, "-pitch", 0);
    s.offset = umKey(a, "-offset", 0);
    if (a.has("-spacing")) s.spacing = umKey(a, "-spacing", 0);
    s.followpins = a.flag("-followpins");
    s.extendToRing = a.flag("-extend_to_core_ring");
    s.extendToBoundary = a.flag("-extend_to_boundary");
    s.snapToTrack = a.flag("-snap_to_grid");
    s.startPower = a.has("-starts_with") ? a.str("-starts_with") == "POWER" : g.startPower;
    s.count = a.integer("-number_of_straps", 0);
    g.stripes.push_back(s);
  });
  addCmd("add_pdn_ring", G, "add core rings", {"-grid", "-layers", "-widths", "-spacings", "-core_offsets", "-starts_with", "-nets~"}, {"-add_connect", "-extend_to_boundary~"}, 0, 0, [grid](Args& a) {
    PdnGrid& g = grid(a);
    auto l = a.list("-layers");
    auto w = a.nums("-widths"), s = a.nums("-spacings"), o = a.nums("-core_offsets");
    if (l.size() != 2 || w.empty() || s.empty()) throw Error("-layers {a b}, -widths and -spacings are required");
    PdnRing r;
    for (int i = 0; i < 2; i++) {
      int id = needLayer(l[i]);
      int wd = um(w[w.size() == 2 ? i : 0]), sp = um(s[s.size() == 2 ? i : 0]);
      if (db().tech.layers[id].horizontal) { r.layerH = id; r.widthH = wd; r.spaceH = sp; } else { r.layerV = id; r.widthV = wd; r.spaceV = sp; }
    }
    if (r.layerH < 0 || r.layerV < 0) throw Error("ring layers must have different directions");
    for (int i = 0; i < 4; i++) r.off[i] = o.empty() ? 0 : um(o.size() == 4 ? o[i] : o.size() == 2 ? o[i % 2] : o[0]);
    r.startPower = a.str("-starts_with") == "POWER";
    g.rings.push_back(r);
    if (a.flag("-add_connect")) g.connects.push_back({r.layerH, r.layerV});
  });
  addCmd("add_pdn_connect", G, "connect two layers of the grid with vias", {"-grid", "-layers", "-cut_pitch~", "-max_rows~", "-max_columns~", "-fixed_vias~", "-dont_use_vias~", "-ongrid~", "-split_cuts~"}, {}, 0, 0, [grid](Args& a) {
    auto l = a.list("-layers");
    if (l.size() != 2) throw Error("-layers needs two layers");
    grid(a).connects.push_back({needLayer(l[0]), needLayer(l[1])});
  });
  addCmd("reset_pdn", G, "forget all grid definitions", {}, {}, 0, 0, [](Args&) { pdn().grids.clear(); });
  addCmd("pdngen", G, "build the power grid", {}, {"-skip_trim~", "-dont_add_pins~", "-verbose", "-reset", "-ripup"}, 0, 1, [](Args& a) {
    if (a.flag("-reset")) { pdn().grids.clear(); return; }
    if (a.flag("-ripup")) { for (auto& n : db().nets) if (isPG(n.use)) { n.swires.clear(); n.svias.clear(); } return; }
    if (!pdn().gc.empty()) globalConnect(db(), pdn());
    generatePdn(db(), pdn());
  });
  addCmd("analyze_power_grid", G, "static IR drop of a supply net; the current comes from report_power, the supply feeds both ends of the top straps or the points of -vsrc (x y ?drop? in um and V)", {"-net", "-voltage", "-vsrc", "-voltage_file"}, {}, 0, 0, [](Args& a) {
    IrOptions o;
    std::string net = a.str("-net");
    o.net = net.empty() ? pdn().power : db().findNet(net);
    if (o.net < 0 || !isPG(db().nets[o.net].use)) throw Error("-net needs a power or ground net");
    if (!sta().hasLib()) throw Error("read a Liberty library first");
    o.voltage = a.num("-voltage", sta().corners[0].libs[0]->voltage);
    std::vector<Sta::Power> power;
    sta().computePower(&power);
    for (auto& p : power) o.power.push_back(p.total());
    if (a.has("-vsrc")) {
      std::ifstream f(a.str("-vsrc"));
      if (!f) throw Error("cannot read " + a.str("-vsrc"));
      std::string line;
      while (std::getline(f, line)) {
        if (line.find('#') != std::string::npos) line.resize(line.find('#'));
        std::istringstream is(line);
        double x, y, d = 0;
        if (!(is >> x >> y)) continue;
        is >> d;
        o.sources.push_back({Point(db().toDbu(x), db().toDbu(y)), d});
      }
    }
    IrResult r = analyzeIr(db(), o);
    const std::string& nm = db().nets[o.net].name;
    out("IR drop of net %s", nm.c_str());
    out("  supply voltage   %.3f V at %d points", o.voltage, r.sources);
    out("  total current    %.4g mA", r.current);
    out("  worst drop       %.3f mV (%.2f%%)%s", r.worst * 1e3, 100 * r.worst / o.voltage, r.worstInst >= 0 ? (" at " + db().insts[r.worstInst].name).c_str() : "");
    out("  average drop     %.3f mV", r.average * 1e3);
    out("  network          %d nodes, %d resistors, %d iterations, residual %.1e", r.nodes, r.resistors, r.iterations, r.residual);
    out("  %-8s %14s %14s %8s", "layer", "worst density", "limit", "over");
    for (auto& y : r.layers) {
      const Layer& L = db().tech.layers[y.layer];
      out("  %-8s %9.4f %-5s %8s %13d", L.name.c_str(), y.maxDensity, L.isCut() ? "mA/cut" : "mA/um", y.limit > 0 ? strf("%.3f", y.limit).c_str() : "-", y.over);
    }
    if (r.floating) warn("IR", 3, "%d cells have no path to the supply of %s", r.floating, nm.c_str());
    if (a.has("-voltage_file")) {
      FILE* f = fopen(a.str("-voltage_file").c_str(), "w");
      if (!f) throw Error("cannot write " + a.str("-voltage_file"));
      fprintf(f, "# instance x y drop_mV\n");
      for (size_t i = 0; i < r.drop.size(); i++) if (r.drop[i] >= 0) { Point c = db().instBox((int)i).center(); fprintf(f, "%s %.3f %.3f %.4f\n", db().insts[i].name.c_str(), db().toUm(c.x), db().toUm(c.y), r.drop[i] * 1e3); }
      fclose(f);
    }
    metric("ir_drop_worst_mv_" + nm, r.worst * 1e3);
    irMaps()[nm] = r.drop;
    a.ret(strf("%.6g", r.worst * 1e3));
  });
  addCmd("check_power_grid", G, "look for shorts and opens in the power grid", {"-net"}, {}, 0, 0, [](Args& a) { a.ret(strf("%d", checkPowerGrid(db(), true))); });
}

std::map<std::string, std::vector<float>>& irMaps() { static std::map<std::string, std::vector<float>> m; return m; }

static GplOptions& gplOpt() { static GplOptions o; return o; }

static void registerPlace() {
  const char* G = "placement";
  addCmd("set_placement_padding", G, "keep free sites next to cells during global placement", {"-left", "-right", "-masters", "-instances"}, {"-global"}, 0, 0, [](Args& a) {
    if (a.has("-masters") || a.has("-instances")) { warn("GPL", 20, "padding of single cells is not supported, the command is left out"); return; }
    gplOpt().padLeft = a.integer("-left", 0);
    gplOpt().padRight = a.integer("-right", 0);
  });
  addCmd("global_placement", G, "analytical placement of the standard cells",
         {"-density", "-overflow", "-bin_grid_count", "-pad_left", "-pad_right", "-max_iterations", "-init_density_penalty", "-density_lb_addon", "-hor_layers", "-ver_layers"},
         {"-timing_driven", "-routability_driven", "-skip_io", "-incremental", "-skip_initial_place", "-place_ios", "-quiet"}, 0, 0, [](Args& a) {
    GplOptions o = gplOpt();
    std::string d = a.str("-density", "auto");
    if (d != "auto" && d != "uniform") o.density = toNum(d, "-density");
    if (d == "uniform") o.densityAddon = 0;
    if (a.has("-density_lb_addon")) o.densityAddon = a.num("-density_lb_addon", 0.1);
    o.overflow = a.num("-overflow", 0.1);
    o.bins = a.integer("-bin_grid_count", 0);
    o.padLeft = a.integer("-pad_left", o.padLeft);
    o.padRight = a.integer("-pad_right", o.padRight);
    o.maxIter = a.integer("-max_iterations", 1000);
    o.lambda0 = a.num("-init_density_penalty", 8e-5);
    o.timing = a.flag("-timing_driven");
    o.routability = a.flag("-routability_driven");
    if (o.routability) o.congestion = congestionEstimate;
    o.skipIo = a.flag("-skip_io");
    o.incremental = a.flag("-incremental") || a.flag("-skip_initial_place");
    o.verbose = !a.flag("-quiet");
    if (a.flag("-place_ios")) {
      PinOptions po = pinOpt();
      if (!a.has("-hor_layers") || !a.has("-ver_layers")) throw Error("-place_ios needs -hor_layers and -ver_layers");
      po.horLayer = needLayer(a.str("-hor_layers"));
      po.verLayer = needLayer(a.str("-ver_layers"));
      bool any = false;
      for (auto& p : db().ports) any |= !p.dead && !isPG(p.use) && !p.placed;
      if (any) placePins(db(), po);
      o.movePins = [po] { setQuiet(true); try { placePins(db(), po); } catch (...) { setQuiet(false); throw; } setQuiet(false); };
    }
    if (o.timing) {
      if (sta().sdc.clocks.empty()) { warn("GPL", 20, "no clock is defined, placing without timing"); o.timing = false; }
      else if (sta().par.mode != Parasitics::PLACEMENT) { sta().par.mode = Parasitics::PLACEMENT; sta().par.setDefaultWireRc(); }
    }
    globalPlace(db(), &sta(), o);
    changedPlacement();
  });
  addCmd("legalize_placement", G, "move cells to legal sites with little displacement", {}, {}, 0, 0, [](Args&) { legalize(db()); changedPlacement(); });
  addCmd("detailed_placement", G, "legalize the placement", {"-max_displacement~"}, {"-disallow_one_site_gaps~"}, 0, 0, [](Args&) { legalize(db()); changedPlacement(); });
  addCmd("improve_placement", G, "shorten wires by swapping, moving and reordering cells; -routability_driven keeps cells out of crowded areas", {"-passes"}, {"-routability_driven"}, 0, 0, [](Args& a) {
    DetailOptions o;
    o.passes = a.integer("-passes", 3);
    if (a.has("-routability_driven")) o.congestion = congestionEstimate;
    improvePlacement(db(), o);
    changedPlacement();
  });
  addCmd("optimize_mirroring", G, "mirror cells to shorten wires", {}, {}, 0, 0, [](Args&) { mirrorCells(db(), nullptr); changedPlacement(); });
  addCmd("check_placement", G, "check rows, sites, orientation and overlaps", {}, {"-verbose"}, 0, 0, [](Args& a) { a.ret(strf("%d", checkPlacement(db(), true))); });
  addCmd("filler_placement", G, "fill the gaps between cells", {"-prefix"}, {}, 1, 1, [](Args& a) {
    std::vector<int> m;
    for (auto& p : tclList(a.pos[0])) for (size_t i = 0; i < db().macros.size(); i++) if (globMatch(p, db().macros[i].name)) m.push_back((int)i);
    placeFillers(db(), m, a.str("-prefix", "FILLER_"));
  });
  addCmd("remove_fillers", G, "delete the filler cells", {}, {}, 0, 0, [](Args&) { info("DPL", 33, "removed %d filler cells", removeFillers(db())); });
}

void registerPhys() {
  registerFloorplan();
  registerPower();
  registerPlace();
}

}  // namespace hue

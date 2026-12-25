// File input/output, design statistics and netlist edits.
#include <algorithm>
#include <map>

#include "io/io.h"
#include "shell/shell.h"
#include "ui/html.h"
#include "ui/image.h"
#include "util/log.h"
#include "util/parallel.h"

namespace hue {

static Db& db() { return app().db; }
static Sta& sta() { return app().sta; }

static int needMacro(const std::string& n0) {
  std::string n = n0.compare(0, 9, "lib_cell:") == 0 ? n0.substr(9) : n0;
  size_t s = n.rfind('/');
  if (s != std::string::npos) n = n.substr(s + 1);
  int m = db().findMacro(n);
  if (m < 0) throw Error("no library cell named \"" + n + "\"");
  return m;
}

void registerIo() {
  const char* G = "files";
  addCmd("read_lef", G, "read technology and cell LEF files", {}, {"-tech", "-library"}, 1, -1, [](Args& a) { for (auto& f : a.pos) readLef(db(), f); });
  auto lib = [](Args& a) {
    int c = 0;
    if (a.has("-corner")) { c = sta().findCorner(a.str("-corner")); if (c < 0) c = sta().defineCorner(a.str("-corner")); }
    for (auto& f : a.pos) sta().addLiberty(f, c);
  };
  addCmd("read_liberty", G, "read Liberty timing libraries", {"-corner"}, {"-min~", "-max~", "-infer_latches"}, 1, -1, lib);
  addCmd("read_lib", G, "same as read_liberty", {"-corner"}, {"-min~", "-max~"}, 1, -1, lib);
  addCmd("read_verilog", G, "read gate-level Verilog", {}, {}, 1, -1, [](Args& a) { for (auto& f : a.pos) readVerilog(f); });
  addCmd("link_design", G, "build the netlist of the top module", {}, {}, 1, 1, [](Args& a) {
    linkDesign(db(), a.pos[0]);
    sta().sdc.clear();
    sta().par.mode = Parasitics::ZERO;
    sta().par.invalidateAll();
    sta().invalidate();
  });
  addCmd("read_def", G, "read a DEF file", {}, {"-floorplan_initialize", "-incremental"}, 1, 1, [](Args& a) {
    bool fp = a.flag("-floorplan_initialize") || a.flag("-incremental");
    const bool fresh = !db().linked;  // the DEF brings the netlist
    readDef(db(), a.pos[0], fp);
    if (fresh) sta().sdc.clear();
    sta().par.invalidateAll();
    sta().invalidate();
  });
  addCmd("write_def", G, "write the design as DEF 5.8", {}, {}, 1, 1, [](Args& a) { writeDef(db(), a.pos[0]); });
  auto gds = [](Args& a) {
    GdsOptions o;
    o.mapFile = a.str("-layer_map");
    o.cellFiles = a.list("-merge");
    writeGds(db(), a.pos[0], o);
  };
  addCmd("write_gds", G, "write the layout as GDSII; -merge lists the GDS files of the libraries", {"-layer_map", "-merge"}, {}, 1, 1, gds);
  addCmd("write_verilog", G, "write the netlist", {"-remove_cells"}, {"-include_pwr_gnd"}, 1, 1, [](Args& a) { writeVerilog(db(), a.pos[0], a.flag("-include_pwr_gnd"), a.list("-remove_cells")); });
  addCmd("write_cdl", G, "write a SPICE netlist for LVS; -masters lists the CDL files of the libraries", {"-masters"}, {"-include_fillers"}, 1, 1, [](Args& a) { writeCdl(db(), a.pos[0], a.list("-masters"), a.flag("-include_fillers")); });
  addCmd("write_html", G, "write a layout viewer that opens in a web browser: cells, wires, timing paths, heat maps", {"-paths", "-title", "-page"}, {}, 1, 1, [](Args& a) {
    HtmlOptions o;
    o.file = a.pos[0];
    o.paths = a.integer("-paths", 50);
    o.title = a.str("-title");
    o.page = a.str("-page");
    o.ir = &irMaps();
    size_t n = writeHtml(db(), sta(), app().grt, o);
    info("GUI", 6, "wrote %s, %.1f MB", o.file.c_str(), n / 1048576.0);
  });
  addCmd("save_image", G, "draw the layout into a PNG file; -area is in um, -highlight takes nets and cells", {"-width", "-area", "-layers", "-highlight"}, {"-no_cells", "-no_power", "-no_routes"}, 1, 1, [](Args& a) {
    ImageOptions o;
    o.file = a.pos[0];
    o.width = a.integer("-width", 1600);
    if (a.has("-area")) {
      auto v = a.nums("-area");
      if (v.size() != 4 || v[2] <= v[0] || v[3] <= v[1]) throw Error("-area takes {x1 y1 x2 y2} in um");
      o.area = Rect(db().toDbu(v[0]), db().toDbu(v[1]), db().toDbu(v[2]), db().toDbu(v[3]));
    }
    if (a.has("-layers")) {
      o.layers.assign(db().tech.layers.size(), 0);
      for (auto& n : a.list("-layers")) { int l = db().tech.findLayer(n); if (l < 0) throw Error("no layer named \"" + n + "\""); o.layers[l] = 1; }
    }
    o.cells = !a.flag("-no_cells");
    o.grid = !a.flag("-no_power");
    o.routes = !a.flag("-no_routes");
    if (a.has("-highlight")) for (auto& q : resolve(a.str("-highlight"), "nc")) {
      if (q.kind == Obj::NET) o.nets.push_back(q.id);
      else if (q.kind == Obj::CELL) o.insts.push_back(q.id);
    }
    saveImage(db(), o);
    info("GUI", 10, "wrote %s", o.file.c_str());
  });
  addCmd("write_guides", G, "write the global routing guides", {}, {}, 1, 1, [](Args& a) { writeGuides(db(), a.pos[0]); });
  addCmd("read_guides", G, "read routing guides", {}, {}, 1, 1, [](Args& a) { readGuides(db(), a.pos[0]); });

  auto area = [](const Rect& r) {
    std::vector<std::string> v;
    for (int x : {r.lx, r.ly, r.hx, r.hy}) v.push_back(strf("%g", (double)x / db().tech.dbu));
    return v;
  };
  addCmd("core_area", "design", "corners of the core in um", {}, {}, 0, 0, [area](Args& a) { a.retList(area(db().core)); });
  addCmd("die_area", "design", "corners of the die in um", {}, {}, 0, 0, [area](Args& a) { a.retList(area(db().die)); });
  auto cells = [] {
    double ar = 0;
    for (auto& i : db().insts) if (!i.dead && !db().mac(i).isFiller()) ar += (double)db().mac(i).w * db().mac(i).h;
    return ar;
  };
  addCmd("design_area", "design", "area of all cells but the fillers in um2", {}, {}, 0, 0, [cells](Args& a) { a.ret(db().toUm2(cells())); });
  addCmd("report_design_area", "design", "cell area and utilisation of the rows", {}, {}, 0, 0, [cells](Args&) {
    double ar = cells(), c = db().coreArea(), blocks = 0;
    for (auto& i : db().insts) if (!i.dead && !db().mac(i).isCore()) blocks += (double)db().mac(i).w * db().mac(i).h;
    double u = c > 0 ? (ar - blocks) / c : 0;
    if (blocks > 0) out("Design area %.0f u^2, %.0f of it in macros, %.1f%% utilization of the rows.", db().toUm2(ar), db().toUm2(blocks), 100 * u);
    else out("Design area %.0f u^2 %.1f%% utilization.", db().toUm2(ar), 100 * u);
    metric("cell_area_um2", db().toUm2(ar));
    if (blocks > 0) metric("macro_area_um2", db().toUm2(blocks));
    if (c > 0) metric("utilization", u);
  });
  addCmd("report_cell_usage", "design", "number and area of cells by type", {}, {"-verbose"}, 0, 0, [](Args& a) {
    std::map<std::string, std::pair<int, double>> g, m;
    int n = 0;
    double tot = 0;
    for (size_t i = 0; i < db().insts.size(); i++) {
      const Inst& I = db().insts[i];
      if (I.dead) continue;
      const Macro& M = db().mac(I);
      const LibCell* lc = sta().hasLib() ? sta().cell((int)i) : nullptr;
      double ar = db().toUm2((double)M.w * M.h);
      std::string k = M.isBlock() ? "Macro" : M.isFiller() ? "Fill cell" : M.sub == "WELLTAP" || M.cls == "ENDCAP" ? "Tap cell" : lc && lc->isICG ? "Clock gate" : lc && lc->isSeq() ? "Sequential cell"
                      : lc && lc->isBuf ? (I.src == Src::TIMING ? "Timing repair buffer" : I.src == Src::DIST && I.name.compare(0, 6, "clkbuf") == 0 ? "Clock buffer" : "Buffer") : lc && lc->isInv ? "Inverter" : "Combinational cell";
      g[k].first++; g[k].second += ar;
      m[M.name].first++; m[M.name].second += ar;
      n++; tot += ar;
    }
    out("%-32s %8s %12s", "Cell type", "Count", "Area");
    for (auto& x : g) out("  %-30s %8d %12.2f", x.first.c_str(), x.second.first, x.second.second);
    out("  %-30s %8d %12.2f", "Total", n, tot);
    if (a.flag("-verbose")) for (auto& x : m) out("  %-30s %8d %12.2f", x.first.c_str(), x.second.first, x.second.second);
  });
  addCmd("report_design", "design", "summary of the loaded design", {}, {}, 0, 0, [](Args&) {
    int nn = 0, np = 0;
    for (auto& n : db().nets) if (!n.dead && !isPG(n.use)) { nn++; np += (int)n.pins.size(); }
    out("Design %s: %d instances, %d nets, %d pins, %d ports", db().design.c_str(), db().liveInsts(), nn, np, (int)db().ports.size());
    out("Die  %.3f x %.3f um", db().toUm(db().die.w()), db().toUm(db().die.h()));
    if (!db().rows.empty()) out("Core %.3f x %.3f um, %d rows", db().toUm(db().core.w()), db().toUm(db().core.h()), (int)db().rows.size());
    if (db().hasPlacement()) out("HPWL %.1f um", db().toUm(db().totalHpwl()));
  });
  addCmd("report_wire_length", "design", "routed wire length and vias per layer", {}, {}, 0, 0, [](Args&) {
    std::vector<int64_t> len(db().tech.layers.size(), 0);
    std::vector<int> via(db().tech.layers.size(), 0);
    int64_t tl = 0;
    int tv = 0;
    for (auto& n : db().nets) {
      if (n.dead) continue;
      for (auto& w : n.wires) { int64_t l = manhattan(w.a, w.b); len[w.layer] += l; tl += l; }
      for (auto& v : n.vias) { via[db().tech.vias[v.via].cut]++; tv++; }
    }
    out("%-10s %14s %10s", "Layer", "Length (um)", "Vias up");
    for (int l = 1; l <= db().tech.numRouting(); l++) {
      int c = l < (int)db().tech.cuts.size() ? db().tech.cuts[l] : -1;
      out("%-10s %14.1f %10d", db().tech.rl(l).name.c_str(), db().toUm(len[db().tech.routing[l]]), c >= 0 ? via[c] : 0);
    }
    out("%-10s %14.1f %10d", "Total", db().toUm(tl), tv);
    metric("route_length_um", db().toUm(tl));
    metric("route_vias", tv);
  });
  addCmd("replace_cell", "design", "swap the library cell of an instance", {}, {}, 2, 2, [](Args& a) {
    int m = needMacro(a.pos[1]);
    for (int i : resolveInsts(a.pos[0])) {
      int old = db().insts[i].macro;
      if (!db().swapMacro(i, m)) throw Error("the pins of " + db().macros[m].name + " do not match " + db().insts[i].name);
      sta().instResized(i, old);
    }
  });
  addCmd("size_cell", "design", "same as replace_cell", {}, {}, 2, 2, [](Args& a) { std::string r; if (!evalScript(tclMerge({"replace_cell", a.pos[0], a.pos[1]}), r)) throw Error(r); });
  addCmd("make_instance", "design", "create an instance", {}, {}, 2, 2, [](Args& a) { db().addInst(a.pos[0], needMacro(a.pos[1])); sta().invalidate(); });
  addCmd("delete_instance", "design", "delete instances", {}, {}, 1, 1, [](Args& a) { for (int i : resolveInsts(a.pos[0])) db().deleteInst(i); sta().invalidate(); });
  addCmd("make_net", "design", "create a net", {}, {}, 1, 1, [](Args& a) { db().addNet(a.pos[0]); sta().invalidate(); });
  addCmd("delete_net", "design", "delete nets", {}, {}, 1, 1, [](Args& a) { for (int n : resolveNets(a.pos[0])) db().deleteNet(n); sta().invalidate(); });
  addCmd("connect_pin", "design", "connect a pin to a net", {}, {}, 2, 2, [](Args& a) { auto n = resolveNets(a.pos[0]); if (n.empty()) return; for (int p : resolvePins(a.pos[1])) db().connect(p, n[0]); sta().invalidate(); });
  addCmd("disconnect_pin", "design", "disconnect a pin", {}, {}, 1, 2, [](Args& a) { for (int p : resolvePins(a.pos.back())) db().disconnect(p); sta().invalidate(); });
  addCmd("place_inst", "design", "place an instance; x and y are its lower left corner in um", {}, {"-fixed"}, 3, 4, [](Args& a) {
    Orient o = Orient::N;
    if (a.pos.size() > 3 && !parseOrient(a.pos[3], o)) throw Error("bad orientation " + a.pos[3]);
    for (int i : resolveInsts(a.pos[0])) {
      Inst& I = db().insts[i];
      I.x = db().toDbu(toNum(a.pos[1], "x"));
      I.y = db().toDbu(toNum(a.pos[2], "y"));
      if (a.pos.size() > 3) I.o = o;
      I.stat = a.flag("-fixed") ? PStat::FIXED : PStat::PLACED;
    }
    db().placeRev++;
    sta().par.invalidateAll();
    sta().invalidate();
  });
  addCmd("set_thread_count", "shell", "threads used by the engines (0 = all cores)", {}, {}, 1, 1, [](Args& a) { setThreadCount(a.pos[0] == "max" ? 0 : (int)toNum(a.pos[0], "threads")); });
  addCmd("report_layers", "design", "technology layers", {}, {}, 0, 0, [](Args&) {
    out("%-10s %-4s %8s %8s %8s %10s %10s", "Layer", "Dir", "Pitch", "Width", "Space", "ohm/um", "fF/um");
    for (int l = 1; l <= db().tech.numRouting(); l++) {
      const Layer& L = db().tech.rl(l);
      out("%-10s %-4s %8.3f %8.3f %8.3f %10.4g %10.4g", L.name.c_str(), L.horizontal ? "H" : "V", db().toUm(L.pitch()), db().toUm(L.width), db().toUm(L.spacingFor(L.width, 0)), Parasitics::layerR(L, db().tech) * 1e3,
          Parasitics::layerC(L, db().tech) * 1e3);
    }
  });
}

}  // namespace hue

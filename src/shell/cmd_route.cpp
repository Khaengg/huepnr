// Routing commands.
#include "grt/grt.h"
#include "io/io.h"
#include "shell/shell.h"
#include "util/log.h"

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
  g->congestionMap(ratio);
  return true;
}

static void useGlobalParasitics() {
  Parasitics& P = sta().par;
  P.setDefaultWireRc();
  P.builder = [](int net, RcTree& t) { return app().grt.buildRc(net, t); };
  P.mode = Parasitics::GLOBAL;
  P.invalidateAll();
  sta().invalidate();
}

void registerRoute() {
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
  addCmd("set_macro_extension", G, "accepted for compatibility, has no effect", {}, {}, 0, 1, [](Args&) {});
  addCmd("global_route", G, "plan the nets on a tile grid", {"-guide_file", "-congestion_iterations", "-congestion_report_file", "-tile_tracks"}, {"-verbose", "-allow_congestion", "-quiet"}, 0, 0, [](Args& a) {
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
  addCmd("report_congestion", G, "use of the routing layers", {}, {}, 0, 0, [](Args&) {
    if (!app().grt.ready()) throw Error("run global_route first");
    app().grt.report();
  });
  addCmd("write_guides", G, "write the global routes", {}, {}, 1, 1, [](Args& a) { writeGuides(db(), a.pos[0]); });
  addCmd("read_guides", G, "read global routes", {}, {}, 1, 1, [](Args& a) { readGuides(db(), a.pos[0]); });
}

}  // namespace hue

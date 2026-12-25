// Netlist optimisation: design rules, timing repair, tie cells.
#include <cmath>

#include "fp/fp.h"
#include "rsz/rsz.h"
#include "shell/shell.h"
#include "util/log.h"

namespace hue {

static Db& db() { return app().db; }
static Sta& sta() { return app().sta; }

static RszOptions options(Args& a) {
  RszOptions o;
  double tu = sta().timeUnit;
  o.slewMargin = a.num("-slew_margin", 0);
  o.capMargin = a.num("-cap_margin", 0);
  o.maxWire = a.num("-max_wire_length", 0);
  o.setupMargin = a.num("-setup_margin", 0) * tu;
  o.holdMargin = a.num("-hold_margin", 0) * tu;
  o.maxUtil = a.num("-max_utilization", 0);
  o.tnsPercent = a.num("-repair_tns", 100);
  if (o.tnsPercent <= 1) o.tnsPercent *= 100;
  o.maxPasses = a.integer("-max_passes", 0);
  o.maxBufferPercent = a.num("-max_buffer_percent", 20);
  o.allowSetupViolations = a.flag("-allow_setup_violations");
  o.pinSwap = !a.flag("-skip_pin_swap");
  o.buffering = !a.flag("-skip_buffering");
  o.sizing = !a.flag("-skip_sizing");
  return o;
}

// New cells need their supply pins before routing and DEF output.
static void hookPower() { connectNewCells(db(), pdn()); }

static void needPlacement() {
  if (sta().par.mode == Parasitics::ZERO) {
    if (!db().hasPlacement()) throw Error("place the cells first");
    if (sta().par.signal.r == 0) sta().par.setDefaultWireRc();
    sta().par.mode = Parasitics::PLACEMENT;
    sta().par.invalidateAll();
    sta().invalidate();
    info("RSZ", 30, "wire delays are estimated from the placement");
  }
}

// Largest difference between the incrementally kept slacks and a calculation from scratch.
static double timingDrift() {
  Sta& s = sta();
  std::vector<std::array<float, 2>> a(db().pins.size());
  for (size_t p = 0; p < a.size(); p++) a[p] = {s.pinSlack((int)p, MIN), s.pinSlack((int)p, MAX)};
  s.par.invalidateAll();
  s.invalidate();
  double d = 0;
  std::string worst;
  for (size_t p = 0; p < a.size(); p++) for (int mm = 0; mm < 2; mm++) {
    double x = a[p][mm], y = s.pinSlack((int)p, mm);
    if (x > kUnset / 4 && y > kUnset / 4) continue;
    if (std::fabs(x - y) > d) { d = std::fabs(x - y); worst = strf("%s %s slack %g, from scratch %g", db().pinName((int)p).c_str(), mm ? "max" : "min", x, y); }
  }
  if (d > 1e-3) out("%s", worst.c_str());
  return d;
}

void registerOpt() {
  const char* G = "optimisation";
  addCmd("check_incremental_timing", G, "compare the incrementally updated slacks with a calculation from scratch; returns the largest difference", {}, {}, 0, 0, [](Args& a) { a.ret(strf("%g", timingDrift() / sta().timeUnit)); });
  addCmd("repair_design", G, "buffer and size nets that violate slew, load, fanout or length limits",
         {"-max_wire_length", "-slew_margin", "-cap_margin", "-max_utilization"}, {"-verbose", "-pre_placement"}, 0, 0, [](Args& a) {
           needPlacement();
           RszOptions o = options(a);
           int n = app().rsz.repairDesign(o);
           hookPower();
           a.ret(strf("%d", n));
         });
  addCmd("repair_timing", G, "repair setup (default) and hold violations by sizing, buffering and pin swapping",
         {"-setup_margin", "-hold_margin", "-max_utilization", "-repair_tns", "-max_passes", "-max_buffer_percent", "-slew_margin", "-cap_margin", "-recover_power", "-sequence"},
         {"-setup", "-hold", "-allow_setup_violations", "-skip_pin_swap", "-skip_buffering", "-skip_sizing", "-skip_gate_cloning", "-skip_buffer_removal", "-verbose"}, 0, 0, [](Args& a) {
           needPlacement();
           RszOptions o = options(a);
           if (a.has("-recover_power")) app().rsz.recoverArea(o);
           else {
             bool s = a.flag("-setup"), h = a.flag("-hold");
             if (s || !h) app().rsz.repairSetup(o);
             if (h || !s) app().rsz.repairHold(o);
           }
           hookPower();
         });
  addCmd("recover_area", G, "make cells with spare slack smaller", {"-setup_margin", "-hold_margin"}, {}, 0, 0, [](Args& a) { needPlacement(); app().rsz.recoverArea(options(a)); });
  auto isHi = [](const std::string& s) {
    size_t k = s.rfind('/');
    std::string c = s.substr(0, k), p = k == std::string::npos ? "" : s.substr(k + 1);
    if ((k = c.rfind('/')) != std::string::npos) c = c.substr(k + 1);
    LibCell* lc = sta().findLibCell(c);
    if (!lc) throw Error("no library cell named \"" + c + "\"");
    for (auto& q : lc->ports) if (q.dir == PinDir::OUTPUT && (p.empty() || q.name == p) && !q.func.empty()) return q.func.nodes.back().op == LibFunc::ONE;
    throw Error("\"" + s + "\" is not the output of a tie cell");
  };
  addCmd("insert_tiecells", G, "drive constant pins with tie cells, one per pin", {"-prefix"}, {}, 1, 2, [isHi](Args& a) {
    std::string hi, lo;
    for (auto& s : a.pos) (isHi(s) ? hi : lo) = s;
    app().rsz.insertTieCells(hi, lo);
    hookPower();
  });
}

}  // namespace hue

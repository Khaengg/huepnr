// HuePnR - timing constraints. All values in internal units (ns, pF).
#pragma once
#include <array>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "sta/liberty.h"

namespace hue {

struct Clock {
  std::string name;
  double period = 0;
  double wave[2] = {0, 0};   // rise and fall time
  std::vector<int> pins;     // source pins; empty for a virtual clock
  bool propagated = false;
  double latency[2][2] = {{0, 0}, {0, 0}};     // network latency [MIN/MAX][edge]
  double srcLatency[2][2] = {{0, 0}, {0, 0}};
  double uncSetup = 0, uncHold = 0;
  double slew[2][2] = {{0, 0}, {0, 0}};        // set_clock_transition
  bool dead = false;
  // Generated clocks.
  bool generated = false;
  int master = -1, masterPin = -1;
  int divideBy = 1, multiplyBy = 1;
  bool invert = false;
  std::vector<int> edges;
  double edge(int rf) const { return wave[rf]; }
};

struct IoDelay {
  int pin = -1;
  int clock = -1;
  bool clockFall = false;
  double v[2][2] = {{0, 0}, {0, 0}};  // [MIN/MAX][rf]
  bool has[2] = {false, false};
  int refPin = -1;                             // -reference_pin: counts from the clock arrival here
  bool noSource = false, noNetwork = false;    // latencies that the value already includes
};

struct PointSet {
  std::unordered_set<int> pins;
  std::unordered_set<int> clocks;
  bool empty() const { return pins.empty() && clocks.empty(); }
};

struct ThruSet {
  std::unordered_set<int> pins;
  int rf = -1;  // edge at the pins, -1 for both
};

struct PathException {
  enum Type { FALSE_PATH, MULTICYCLE, MAX_DELAY, MIN_DELAY, GROUP } type = FALSE_PATH;
  bool setup = true, hold = true;
  int mult = 1;
  bool startClk = false;  // -start
  double value = 0;
  bool hasFrom = false, hasTo = false;
  PointSet from, to;
  int fromRf = -1, toRf = -1;  // -rise_from and the like, -1 for both edges
  int endRf = -1;              // -rise or -fall: data edge at the end point
  std::vector<ThruSet> thru;
  bool edges() const {
    for (auto& t : thru) if (t.rf >= 0) return true;
    return fromRf >= 0 || toRf >= 0 || endRf >= 0;
  }
  std::string group;
  bool needsState() const { return !thru.empty() || !from.pins.empty(); }
  int specificity() const {
    return (from.pins.empty() ? 0 : 32) + (to.pins.empty() ? 0 : 16) + (thru.empty() ? 0 : 8) + (from.clocks.empty() ? 0 : 4) +
           (to.clocks.empty() ? 0 : 2);
  }
};

struct ClockUnc { int from = -1, to = -1; double setup = 0, hold = 0; bool hasSetup = false, hasHold = false; };

struct Sdc {
  std::vector<Clock> clocks;
  std::vector<IoDelay> inDelays, outDelays;
  std::vector<PathException> exceptions;
  std::vector<ClockUnc> interUnc;
  std::set<std::pair<int, int>> falseClockPairs;  // from set_clock_groups
  std::unordered_map<int, double> portLoad;       // pin -> pF
  std::unordered_map<int, std::array<std::array<double, 2>, 2>> portSlew;  // pin -> ns [MIN/MAX][edge]
  struct Drive { std::string cell, fromPort, toPort; double inSlew[2] = {0, 0}; };
  std::unordered_map<int, Drive> portDrive;
  std::unordered_map<int, double> portRes;        // set_drive, kOhm
  std::unordered_map<int, int> caseValue;         // pin -> 0/1
  std::unordered_set<int> disabledPins;           // set_disable_timing on pins
  std::set<std::pair<int, int>> disabledArcs;     // from pin, to pin
  double maxTran = 0, maxCap = 0, maxFanout = 0;  // design limits
  std::unordered_map<int, double> pinMaxTran, pinMaxCap, pinMaxFanout;
  std::unordered_map<int, std::array<double, 2>> clkMaxTran;  // limit of a clock's network and data pins, 0 = none
  std::unordered_map<int, std::set<int>> stopClk;             // clocks that end at a pin; empty means all
  double derate[2][2][2] = {{{1, 1}, {1, 1}}, {{1, 1}, {1, 1}}};  // [early/late][cell/net][data/clock]
  std::vector<std::string> log;                   // commands as entered, for write_sdc

  int findClock(const std::string& n) const {
    for (size_t i = 0; i < clocks.size(); i++) if (!clocks[i].dead && clocks[i].name == n) return (int)i;
    return -1;
  }
  bool hasDerate() const {
    for (auto& a : derate) for (auto& b : a) for (double c : b) if (c != 1) return true;
    return false;
  }
  void clear() { *this = Sdc(); }
};

}  // namespace hue

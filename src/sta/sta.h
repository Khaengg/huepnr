// HuePnR - graph-based static timing analysis.
//
// Vertices are database pins. Arrivals are kept per "tag" (launch clock edge, clock or data,
// exception state, launching clock buffer) so that several clocks, false paths, multicycle
// paths and CRPR are handled in one propagation.
#pragma once
#include <functional>
#include <array>
#include <map>
#include <mutex>
#include <set>
#include <memory>
#include <string>
#include <vector>

#include "db/db.h"
#include "sta/liberty.h"
#include "sta/parasitics.h"
#include "sta/sdc.h"

namespace hue {

constexpr float kUnset = 1e30f;

struct Tag {
  int clkEdge = -1;  // clock index * 2 + edge, -1 for unclocked
  bool isClk = false;
  int exc = 0;       // exception state
  int crpr = -1;     // driver pin of the clock net at the launching register
  bool operator<(const Tag& o) const {
    if (clkEdge != o.clkEdge) return clkEdge < o.clkEdge;
    if (isClk != o.isClk) return isClk < o.isClk;
    if (exc != o.exc) return exc < o.exc;
    return crpr < o.crpr;
  }
};

struct Arr {
  int tag;
  float t[2][2];  // [MIN/MAX][RISE/FALL]
  bool has(int mm, int rf) const { return t[mm][rf] < kUnset / 2 && t[mm][rf] > -kUnset / 2; }
};
using ArrVec = std::vector<Arr>;

struct Corner {
  std::string name;
  std::vector<std::unique_ptr<Library>> libs;
  std::vector<LibCell*> cellOf;                      // per macro
  std::vector<std::vector<int>> portToTerm, termToPort;  // per macro
  // Results, per pin.
  std::vector<std::array<std::array<float, 2>, 2>> slew;       // [mm][rf]
  std::vector<std::array<std::array<float, 2>, 2>> wireDelay;  // [mm][rf], at load pins
  std::vector<ArrVec> arr, req;
  std::vector<std::array<float, 2>> slack;                     // [mm]
  std::vector<std::array<float, 2>> elmore;                    // [rf], at load pins
  struct NetCalc { float c[2] = {0, 0}, c1[2] = {0, 0}, c2[2] = {0, 0}, r[2] = {0, 0}; bool valid = false; };
  std::vector<NetCalc> net;
  struct ArcD { float d[2][2][2]; };  // [mm][rf in][rf out]
  std::vector<ArcD> arcD;
  std::vector<char> idealClk;         // clock pins fed by an ideal clock
  LibCell* find(const std::string& n) const {
    for (auto& l : libs) if (LibCell* c = l->find(n)) return c;
    return nullptr;
  }
};

// Load of a wire as its driver sees it: c1 at the driver and c2 behind a resistance; c is the sum.
struct PiLoad { double c = 0, c1 = 0, r = 0, c2 = 0; };

struct PathPoint {
  int pin = -1;
  int rf = RISE;
  float arrival = 0;
  float slew = 0;
  float cap = 0;      // at driver pins
  int fanout = 0;
  bool isClk = false;
  bool cellArc = false;  // the incremental delay is through a cell
};

struct TimingPath {
  int corner = 0;
  int mm = MAX;
  int endPin = -1, startPin = -1;
  int endRf = RISE;
  int tag = -1, clkTag = -1;
  int launchEdge = -1, captureEdge = -1;
  double slack = 0, arrival = 0, required = 0;
  // Pieces of the required time.
  double captureTime = 0;      // ideal capture edge time after cycle accounting
  double launchTime = 0;
  double captureLatency = 0;   // network delay at the capture pin
  double check = 0;            // setup/hold time or external delay
  double uncertainty = 0, crpr = 0;
  bool isOutputDelay = false, isMaxDelay = false;
  int capturePin = -1;
  int captureRf = RISE;
  std::string checkName;       // "library setup time", ...
  std::string group;
  int inputDelayClk = -1;
  double inputDelay = 0, inputLatency = 0;  // of the clock behind the external delay
  std::vector<PathPoint> points;     // launch clock path followed by data path
  std::vector<PathPoint> clkPoints;  // capture clock path
};

struct DrvItem { int pin; double value, limit; int kind; };  // kind: 0 slew, 1 cap, 2 fanout

class Sta {
 public:
  explicit Sta(Db& db);
  Db& db;
  Sdc sdc;
  Parasitics par;
  std::vector<Corner> corners;

  // Units of the first library, used by the shell and the reports.
  double timeUnit = 1, capUnit = 1, resUnit = 1, powerUnit = 1;

  int defineCorner(const std::string& name);
  int findCorner(const std::string& name) const;
  void addLiberty(const std::string& file, int corner);
  bool hasLib() const { return !corners.empty() && !corners[0].libs.empty(); }
  const LibCell* cell(int inst, int corner = 0) const { return cellOfMacro(db.insts[inst].macro, corner); }
  const LibCell* cellOfMacro(int macro, int corner = 0) const;
  const LibPort* port(int pin, int corner = 0) const;
  int portOfPin(int pin, int corner = 0) const;
  int pinOfPort(int inst, int port, int corner = 0) const;
  LibCell* findLibCell(const std::string& n) const { return corners.empty() ? nullptr : corners[0].find(n); }
  void bindMacros();  // refresh macro <-> liberty links

  // --- timing state
  void invalidate();                 // constraints or everything changed
  void netChanged(int net);          // parasitics changed
  void instResized(int inst, int oldMacro);  // same topology, other master
  // After local edits: nets whose pins changed and cells that were added or deleted. Handles
  // buffers, inverters and tie cells; anything that touches registers or clocks needs invalidate().
  void netlistEdited(const std::vector<int>& nets, const std::vector<int>& insts);
  void update();                     // arrivals and endpoint slacks
  void updateRequired();             // slack at every pin
  uint64_t rev() const { return rev_; }

  // --- queries (over all corners)
  double wns(int mm);  // <= 0
  double tns(int mm);
  double worstSlack(int mm);  // signed; kUnset when there is no path
  int violations(int mm);
  float pinSlack(int pin, int mm);
  float endSlack(int pin, int mm) const { return epSlack_.empty() ? kUnset : epSlack_[pin][mm]; }
  float pinSlew(int pin, int mm = MAX);
  float pinArrival(int pin, int mm = MAX);
  float netCap(int net, int corner = 0);
  double pinCap(int pin, int rf, int corner = 0) const;
  bool isClockPin(int pin);          // a clock arrives here
  bool isClockNet(int net);
  int clockOfPin(int pin);           // first clock index or -1
  double clockArrival(int pin, int mm = MAX, int corner = 0);  // latency at a register clock pin
  float edgeSlack(int pin, int rf, int mm = MAX);  // slack of one edge, worst over corners and tags
  bool isRegClk(int pin) const;      // clock pin of a sequential cell
  const std::vector<int>& endpoints() const { return endpoints_; }
  // Pins recomputed so far (full updates count for a quarter). Limits on the effort of an optimizer that use
  // this instead of the time give the same result on every machine.
  uint64_t work() const { return work_; }
  const std::vector<int>& levelOrder() { refreshOrder(); return order_; }
  int level(int pin) const { return level_[pin]; }
  double slewLimit(int pin, int corner = 0) const;
  double capLimit(int pin, int corner = 0) const;
  double fanoutLimit(int pin) const;
  void drvViolations(std::vector<DrvItem>& out);  // worst first per kind
  std::vector<int> violatingEndpoints(int mm, double margin = 0);

  int pathCorner = -1;  // the path searches below look at this corner only; -1 = the worst of all
  // Worst paths ordered by slack. filter may reject an endpoint.
  std::vector<TimingPath> findPaths(int mm, int endpointCount, double slackLimit,
                                    const std::function<bool(const TimingPath&)>& filter = nullptr, int nworst = 1);
  bool worstPathTo(int endPin, int mm, TimingPath& p, int onlyExc = -1);
  // Worst paths that satisfy the points of one exception (used for -from/-through reports).
  std::vector<TimingPath> findGroupPaths(int mm, int endpointCount, double slackLimit, int exc, const std::function<bool(const TimingPath&)>& filter);
  // reg2reg / in2reg / reg2out / in2out / reg2cgate
  std::string pathClass(const TimingPath& p) const;

  // --- delay calculation helpers for the optimizer (corner 0 unless stated)
  // Delay and output slew of one arc type through a cell for a given load.
  void gateDelay(const LibCell& c, const LibArc& a, int rfOut, double inSlew, double load, double& delay, double& slew) const;
  // The same with a wire behind the cell. The tables are read at the effective capacitance.
  void gateDelay(const LibCell& c, const LibArc& a, int rfOut, double inSlew, const PiLoad& load, double span, double& delay, double& slew) const;
  // The cell given for an input port with set_driving_cell, or nullptr.
  const LibCell* drivingCell(int pin, int& outPort, double& inSlew) const;
  // Worst delay over the arcs into the output port.
  double cellDelay(const LibCell& c, int outPort, double inSlew, double load, double* outSlew = nullptr, int fromPort = -1) const;
  bool arcEnabled(int inst, const LibCell& lc, const LibArc& a) const;  // not blocked by constants
  static void outEdges(const LibArc& a, int rfIn, bool out[2]);
  static void wireRamp(double elmore, double slew, double span, double& delay, double& slewOut);
  double slewSpan(int corner = 0) const;  // full swing ramp / measured slew

  std::string tagName(int tag) const;
  const Tag& tag(int id) const { return tags_[id]; }
  int numThreadsHint = 0;

  // Power (mW), see power.cpp.
  struct Power { double internal = 0, switching = 0, leakage = 0; double total() const { return internal + switching + leakage; } };
  struct PowerReport { Power seq, comb, clock, macro, total; };
  PowerReport computePower(std::vector<Power>* perInst = nullptr);
  double defaultActivity = 0.1;  // toggles per clock cycle at inputs and register outputs

 private:
  friend class StaReport;
  struct Rel { double setup = 0, hold = 0; bool valid = false; };
  struct EndEval {  // one data tag against one clock tag
    int corner, mm, rf;
    const Arr* data;
    int clkTag;         // tag id at the clock pin, -1 for an ideal external clock
    int captureEdge;
    double required, slack, check, unc, crpr, captureTime, launchTime, captureArr;
    int capturePin, captureRf;
    const LibArc* arc;
    const IoDelay* od;
    bool maxDelay;
  };

  void buildGraph();
  void refreshOrder();
  void fullPropagate(int c);
  void incrementalPropagate();
  void computePin(int c, int pin);
  void computeDriver(int c, int pin);
  void portDriver(int c, int pin, double slew[2], double delay[2]);
  void computeSource(int c, int pin);
  void computeNet(int c, int net);
  void evalEndpoint(int c, int pin, const std::function<void(const EndEval&)>& fn);
  void updateEndpoint(int pin);
  void requiredCorner(int c);
  void requiredLocal(int c);
  void startRequired(int c, int pin);  // unset, or the check for endpoints
  void pullRequired(int c, int pin);   // from the fanout; also sets the slack
  int internTag(const Tag& t);
  // Exception states of a path that starts at a pin or passes it with an edge.
  int advanceExc(const Tag& t, int pin, int rf);
  int launchExc(int pin, int rf);
  int wireTag(int tag, int loadPin, int rf);
  Rel relation(int launchEdge, int captureEdge);
  // Resolves exceptions; returns false for a false path.
  bool resolveExc(const Tag& t, int endPin, int endRf, int captureEdge, int mm, double& launchTime, double& captureTime, bool& maxDelay);
  bool matchExc(const PathException& e, int id, const Tag& t, int endPin, int endRf, int captureEdge) const;
  double crprCredit(int c, const Tag& launch, int capturePin, int captureTag, int captureRf, int mm);
  int transitTag(int tag, const LibArc& a, int fromPin, int toPin, int rfIn, int rfOut);
  bool prevPoint(int c, int pin, int tag, int mm, int rf, int& ppin, int& ptag, int& prf);
  void tracePath(int c, int pin, int tag, int mm, int rf, std::vector<PathPoint>& pts, int& rootTag);
  bool clockIdeal(int clkEdge) const { return !sdc.clocks[clkEdge / 2].propagated; }
  void fillPath(TimingPath& p, const EndEval& e, int endPin);
  int constValue(int pin) const { return constVal_.empty() ? 2 : constVal_[pin]; }
  void propagateConstants();
  double clkLatency(int clkEdge, int mm) const;
  // Clock edges that an external delay counts from, and the latency in front of it.
  std::vector<int> ioEdges(const IoDelay& d, int c) const;
  double ioLatency(const IoDelay& d, int clkEdge, int c, int mm, int* refTag = nullptr) const;
  void checkReferences();
  void endClocks(ArrVec& v, int pin) const;

  uint64_t rev_ = 0;
  uint64_t graphRev_ = ~0ull;
  bool full_ = true, reqValid_ = false;
  std::vector<int> order_;               // pins by level
  std::vector<int> level_;
  std::vector<int> levelStart_;
  int maxLevel_ = 0;
  bool orderDirty_ = false;
  std::vector<int> arcBase_;             // per inst
  std::vector<char> isEnd_, isSrc_, thruFlag_;
  std::vector<int> endpoints_;
  uint64_t work_ = 0;
  std::unordered_map<int, std::vector<int>> clkAtPin_;
  std::unordered_map<int, std::vector<int>> inDelAtPin_, outDelAtPin_;
  std::unordered_map<int, std::vector<int>> refIn_, refOut_;  // reference pin -> ports whose delays count from it
  std::vector<std::array<float, 2>> epSlack_;
  std::vector<std::array<int8_t, 2>> epCorner_;
  std::vector<Tag> tags_;
  std::map<Tag, int> tagIdx_;
  std::vector<std::vector<std::pair<int, int>>> excStates_;
  std::map<std::vector<std::pair<int, int>>, int> excIdx_;
  std::unordered_map<int, int> launchExcCache_;
  std::map<std::pair<int, int>, Rel> relCache_;
  std::vector<int> dirtyNets_;
  std::vector<int> dirtyPins_;
  std::vector<int> touched_;   // pins recomputed since the last complete set of required times
  bool reqLocal_ = false;      // required times are complete except around touched_
  std::vector<int8_t> constVal_;
  bool useCrpr_ = false;
  bool excEdges_ = false;      // some exception depends on rise or fall
  std::set<std::pair<int, int>> loopSet_;  // broken timing loops (from, to)
  std::mutex* tagMu_;
};

// --- reports (report.cpp)
void reportPath(Sta& sta, const TimingPath& p, const std::string& format, const std::set<std::string>& fields, int digits);
void reportTimingSummary(Sta& sta, int mm);
void reportCheckTypes(Sta& sta, bool slew, bool cap, bool fanout, int maxLines);
// Arrival of a clock at the registers.
struct ClockLatency { int sinks = 0; double min = 0, max = 0, avg = 0; int first = -1, last = -1; };
ClockLatency clockLatency(Sta& sta, int clock);
void reportClockSkew(Sta& sta);

}  // namespace hue

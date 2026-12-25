// HuePnR - gate sizing, buffering and timing repair.
#pragma once
#include <array>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "db/db.h"
#include "sta/sta.h"

namespace hue {

struct RszOptions {
  double slewMargin = 0, capMargin = 0;  // percent of the limits kept free
  double maxWire = 0;                    // um, 0 = no length limit
  double setupMargin = 0, holdMargin = 0;  // ns
  double maxUtil = 0;                    // percent, 0 = no limit
  double tnsPercent = 100;               // share of the violating endpoints to work on
  int maxPasses = 0;                     // 0 = automatic
  bool allowSetupViolations = false;     // during hold repair
  double maxBufferPercent = 20;          // hold buffers, relative to the number of cells
  bool sizing = true, buffering = true, pinSwap = true;
  bool postRoute = false;                // few changes only, every one with exact timing
  bool verbose = true;
};

class Resizer {
 public:
  Resizer(Db& db, Sta& sta) : db_(db), sta_(sta) {}

  // Buffers and sizes drivers until slew, load, fanout and wire length limits hold.
  // Returns the number of nets that were changed.
  int repairDesign(const RszOptions& o);
  int repairSetup(const RszOptions& o);
  int repairHold(const RszOptions& o);
  // Shrinks cells that have more slack than they need; returns the area saved in um^2.
  double recoverArea(const RszOptions& o);
  // Drives constant nets with tie cells: hi and lo are "cell/pin".
  int insertTieCells(const std::string& hi, const std::string& lo);

  struct Stats { int resized = 0, buffers = 0, removed = 0, swapped = 0; };
  const Stats& stats() const { return st_; }

 private:
  friend class BufferTree;
  // --- library
  struct Buf {
    int macro = -1;
    const LibCell* lc = nullptr;
    double cin = 0, area = 0, maxCap = 0;
    // Worst delay and output slew over the load, for a typical input slew.
    std::vector<double> load, delay, slew;
    void eval(double c, double& d, double& s) const;
  };
  void prepare(const RszOptions& o);
  const std::vector<int>& sizes(int macro);  // interchangeable masters, weakest first
  bool usable(const LibCell* lc, int macro) const;
  std::vector<Buf> bufs_;                     // for signal nets, smallest first
  std::vector<Buf> holdBufs_;
  std::unordered_map<std::string, std::vector<int>> eq_;
  std::vector<int> none_;
  double slewKeep_ = 1, capKeep_ = 1;  // share of the slew and load limits that may be used
  double slewTyp_ = 0;     // typical input slew
  double slewGain_ = 0.1;  // delay added downstream per output slew
  double step_ = 0;        // dbu between places for repeaters
  double area(int macro) const { const Macro& m = db_.macros[macro]; return db_.toUm2((double)m.w * m.h); }

  // --- edits with undo
  struct Edit { enum { SWAP, BUFFER, PINS } k; int inst; int old; int net, newNet; std::vector<int> loads; int p, q; };
  std::vector<Edit> log_;
  void swap(int inst, int macro);
  // A buffer that drives the given loads of a net from now on.
  int insertBuffer(int net, const std::vector<int>& loads, int macro, Point at, const char* prefix);
  void swapPins(int p, int q);
  const std::vector<std::vector<int>>& commuting(const LibCell* lc);  // groups of equivalent input ports
  std::unordered_map<const LibCell*, std::vector<std::vector<int>>> comm_;
  void undo(size_t mark);
  void commit() { log_.clear(); }
  bool areaLeft(const RszOptions& o, double extra);
  void warnIfFull(const RszOptions& o, bool problemsLeft);
  bool full_ = false;  // a change was given up because the rows are full
  double usedArea_ = 0;
  double minDelay_ = 0;  // of the fastest hold buffer

  // --- buffering
  struct Opt { float cap, eff, req, area, wire, len; int fan; int buf, node, a, b; };  // wire: delay, len: length in um up to the next buffers
  struct Plan { bool ok = false; double slack = 0, area = 0; int root = -1; std::vector<Opt> opt; std::vector<Point> at; std::vector<int> pin; int driver = -1; };  // driver: master for the driving cell
  enum Mode { DRV, TIMING };
  // Best buffer tree for a net. For DRV the cheapest tree within the limits, for TIMING the one with
  // the best slack. sizes: also try other sizes of the driver. areaWorth: ns per um^2 of buffers.
  Plan plan(int net, Mode mode, const RszOptions& o, bool sizes, double areaWorth = -1);
  int apply(int net, const Plan& p, const char* prefix);  // returns the number of buffers

  // --- timing
  struct Move { double gain = 0; int inst = -1, macro = -1; };
  Move bestSize(int inst, double margin);
  double upstream(int pin, double dCap);  // extra delay of the driver of a pin for dCap more load
  int pinBatch(const RszOptions& o);
  int bufferBatch(const RszOptions& o);
  int fixPath(int endPin, const RszOptions& o);

  // --- Lagrangian relaxation (lagrange.cpp)
  // Every violating or nearly critical endpoint gets a price for its slack. The prices flow back
  // through the netlist, split where paths meet, so each cell knows what its delay is worth.
  std::vector<std::array<float, 2>> flow_;  // um^2 per ns, per pin and edge
  std::vector<double> nu_;                  // share of each endpoint in the price of the worst slack
  double price_ = 1;                        // percent of area paid for one percent of the period
  double period_ = 0, area0_ = 0, violRef_ = 1;
  void startPrices();
  void updatePrices(const RszOptions& o);
  void computeFlow(const RszOptions& o);
  void computeShare(double keep);
  std::vector<std::array<float, 2>> share_;
  int sizeSweep(const RszOptions& o);
  double objective(const RszOptions& o);
  int sizeLagrange(const RszOptions& o, int iterations);
  const std::vector<int>& arcMatch(const LibCell* a, const LibCell* b);
  std::map<std::pair<const LibCell*, const LibCell*>, std::vector<int>> arcMatch_;
  std::map<std::pair<const LibCell*, const LibCell*>, std::vector<int>> portMatch_;
  const std::vector<int>& portMatch(const LibCell* a, const LibCell* b);

  Db& db_;
  Sta& sta_;
  Stats st_;
};

}  // namespace hue

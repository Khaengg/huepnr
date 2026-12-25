// HuePnR - Liberty (NLDM) library model.
// Internal units: ns, pF, kOhm, V, mA, mW, pJ.
#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "db/db.h"

namespace hue {

enum { RISE = 0, FALL = 1 };
enum { MIN = 0, MAX = 1 };  // early / late

struct LibTable {
  // v[i * ny + j]; x is the input (or clock) transition, y the load (or data transition).
  std::vector<float> x, y, v;
  bool empty() const { return v.empty(); }
  double eval(double a, double b) const;
  double maxValue() const;
};

// Boolean function of a pin, up to 16 inputs.
struct LibFunc {
  enum Op : uint8_t { VAR, NOT, AND, OR, XOR, ZERO, ONE };
  struct Node { Op op; int a = -1, b = -1; };
  std::vector<Node> nodes;  // root is the last node; VAR.a = port index
  bool empty() const { return nodes.empty(); }
  // Three-valued evaluation: values are 0, 1 or 2 (unknown).
  int eval(const std::vector<int8_t>& port) const;
  void vars(std::vector<int>& out) const;
};

enum class ArcType : uint8_t {
  COMB, COMB_RISE, COMB_FALL, TRI_ENABLE, TRI_DISABLE, CLKQ_RISE, CLKQ_FALL, PRESET, CLEAR,
  SETUP_RISE, SETUP_FALL, HOLD_RISE, HOLD_FALL, RECOVERY_RISE, RECOVERY_FALL, REMOVAL_RISE, REMOVAL_FALL,
  MIN_PULSE, MIN_PERIOD, OTHER
};
enum class Sense : uint8_t { POS, NEG, NON };
inline bool isCheckArc(ArcType t) { return t >= ArcType::SETUP_RISE; }
inline bool isSetupLike(ArcType t) {
  return t == ArcType::SETUP_RISE || t == ArcType::SETUP_FALL || t == ArcType::RECOVERY_RISE || t == ArcType::RECOVERY_FALL;
}
inline bool isHoldLike(ArcType t) {
  return t == ArcType::HOLD_RISE || t == ArcType::HOLD_FALL || t == ArcType::REMOVAL_RISE || t == ArcType::REMOVAL_FALL;
}

struct LibArc {
  int from = -1, to = -1;  // ports; for checks "to" is the constrained pin and "from" the clock
  ArcType type = ArcType::COMB;
  Sense sense = Sense::NON;
  LibTable delay[2];  // [output edge], or constraint [data edge]
  LibTable slew[2];
};

struct LibPower {
  int port = -1, related = -1;
  LibTable e[2];  // pJ per transition, [edge]
};

struct LibPort {
  std::string name;
  PinDir dir = PinDir::INPUT;
  bool isClock = false, isPG = false;
  double cap[2] = {0, 0};  // [edge]
  double capAvg = 0;
  double maxCap = 0, maxTran = 0, maxFanout = 0, fanoutLoad = 1;
  double mpw[2] = {0, 0};  // minimum pulse width high / low
  std::string funcStr;
  LibFunc func;
  bool clockGateClock = false, clockGateEnable = false, clockGateOut = false;
};

struct LibCell {
  std::string name;
  double area = 0;
  double leakage = 0;  // mW
  bool dontUse = false;
  bool isFF = false, isLatch = false, isICG = false, isMacro = false;
  std::string footprint;
  std::string clockedOn, nextState;
  std::vector<LibPort> ports;
  std::unordered_map<std::string, int> portIdx;
  std::vector<LibArc> arcs;
  std::vector<LibPower> power;
  // Derived.
  int bufIn = -1, bufOut = -1;  // set for buffers and inverters
  bool isBuf = false, isInv = false;
  std::string eqKey;            // cells with the same key are interchangeable
  std::string family;           // name without the drive suffix
  double driveRes = 0;          // kOhm, for ranking sizes
  std::vector<std::vector<int>> arcsTo, arcsFrom;  // arc indices per port
  double intrinsic = 0;
  int findPort(const std::string& n) const {
    auto it = portIdx.find(n);
    return it == portIdx.end() ? -1 : it->second;
  }
  bool isSeq() const { return isFF || isLatch; }
};

struct Library {
  std::string name, file;
  double timeUnit = 1, capUnit = 1, resUnit = 1, powerUnit = 1, voltUnit = 1, currUnit = 1;  // in internal units
  double voltage = 1;
  double inThr[2] = {0.5, 0.5}, outThr[2] = {0.5, 0.5};
  double slewLo[2] = {0.2, 0.2}, slewHi[2] = {0.8, 0.8};
  double slewDerate = 1;
  double defMaxTran = 0, defMaxCap = 0, defMaxFanout = 0, defInCap = 0, defFanoutLoad = 1;
  std::vector<std::unique_ptr<LibCell>> cells;
  std::unordered_map<std::string, LibCell*> byName;
  LibCell* find(const std::string& n) const {
    auto it = byName.find(n);
    return it == byName.end() ? nullptr : it->second;
  }
};

std::unique_ptr<Library> readLiberty(const std::string& file);
bool parseLibFunc(const std::string& s, const LibCell& c, LibFunc& f);

}  // namespace hue

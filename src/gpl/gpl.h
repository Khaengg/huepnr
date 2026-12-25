// HuePnR - analytical global placement (electrostatic density, weighted-average wire length, Nesterov).
#pragma once
#include <functional>
#include <vector>

#include "db/db.h"
#include "sta/sta.h"

namespace hue {

struct GplOptions {
  double density = 0;         // target bin density; 0 = derived from the utilization
  double densityAddon = 0.1;  // share of the remaining free space added to the uniform density
  double overflow = 0.1;      // stop when this fraction of the cell area overflows
  bool timing = false;
  bool routability = false;
  bool skipIo = false;        // ignore nets to IO pins
  bool incremental = false;   // start from the current locations
  int padLeft = 0, padRight = 0;  // sites
  int maxIter = 1000;
  int bins = 0;               // per side, 0 = automatic
  double lambda0 = 8e-5;
  bool verbose = true;
  // Called while cells spread so that IO pins can follow them.
  std::function<void()> movePins;
  // Fills the routing demand / capacity ratio per gcell for the current locations.
  std::function<bool(int& nx, int& ny, std::vector<float>& ratio)> congestion;
};

void globalPlace(Db& db, Sta* sta, const GplOptions& o);

}  // namespace hue

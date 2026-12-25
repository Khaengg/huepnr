// HuePnR - static IR drop and current density of the power grid.
#pragma once
#include <string>
#include <vector>

#include "db/db.h"

namespace hue {

struct IrSource { Point p; double drop = 0; };  // ideal supply; drop in V below the nominal voltage

struct IrOptions {
  int net = -1;
  double voltage = 1;
  std::vector<double> power;       // mW per instance
  std::vector<IrSource> sources;   // empty: both ends of every strap on the top layer
};

struct IrLayer {
  int layer = -1;
  double maxCurrent = 0;   // mA in one wire piece or one via cut
  double maxDensity = 0;   // mA per um of width for wires, mA per cut for vias
  double limit = 0;        // from DCCURRENTDENSITY, 0 = none
  int over = 0;            // pieces above the limit
  Point where;
};

struct IrResult {
  double current = 0;            // mA
  double worst = 0, average = 0;  // V at the cells
  int worstInst = -1;
  int nodes = 0, resistors = 0, sources = 0, iterations = 0, floating = 0;
  double residual = 0;
  std::vector<float> drop;       // V per instance, -1 when not on this net
  std::vector<IrLayer> layers;
};

IrResult analyzeIr(const Db& db, const IrOptions& o);

}  // namespace hue

// HuePnR - detailed routing.
//
// Wires run on the preferred-direction tracks of every layer and change layers where tracks of
// neighbouring layers cross. For each wire piece and each via position the router keeps the
// number of nearby shapes that would break a spacing rule, so a search step can price rule
// violations with one table lookup. Nets are routed inside their global routing guides; nets with
// violations are ripped up and rerouted with growing penalties.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "db/db.h"
#include "drt/shapes.h"

namespace hue {

struct DrtOptions {
  int minLevel = 0, maxLevel = 0;        // signal nets, 0 = automatic
  int clkMinLevel = 0, clkMaxLevel = 0;
  int iterations = 64;
  bool verbose = true;
  std::vector<int> nets;                 // route only these nets and keep the other routes
  // Up to maxLevel, wires of the net do not cross the border of the area. What is inside is then connected
  // to the rest of the net only through a higher layer, which keeps the area free of antenna charge.
  struct Fence { int id, maxLevel; std::vector<Rect> area; };
  std::map<int, std::vector<Fence>> fences;  // by net
};

// Nets without routes, or whose pins changed since they were routed.
std::vector<int> changedNets(const Db& db);

struct DrtResult {
  int violations = 0, open = 0, iterations = 0;
  double wireUm = 0;
  int64_t vias = 0;
  double seconds = 0;
};

DrtResult detailedRoute(Db& db, const DrtOptions& o);

// All rule checks on the current routes.
std::vector<DrcViolation> checkRoutes(const Db& db);
void writeDrcReport(const Db& db, const std::vector<DrcViolation>& v, const std::string& file);

}  // namespace hue

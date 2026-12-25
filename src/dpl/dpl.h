// HuePnR - legalization, detailed placement, fillers and placement checks.
#pragma once
#include <string>
#include <vector>

#include "db/db.h"

namespace hue {

struct LegalizeResult { int cells = 0, moved = 0, failed = 0; double avgDisp = 0, maxDisp = 0; };  // um
// Moves cells onto rows and sites with little displacement. Fixed cells and hard blockages are respected.
LegalizeResult legalize(Db& db, bool verbose = true);

struct DetailOptions {
  int passes = 2;
  const std::vector<float>* netWeight = nullptr;  // per database net
  bool verbose = true;
};
// Swaps, moves, reorders, shifts and mirrors legal cells to shorten wires.
void improvePlacement(Db& db, const DetailOptions& o);
int64_t mirrorCells(Db& db, const std::vector<float>* netWeight);

int checkPlacement(Db& db, bool verbose);  // number of illegal cells
int placeFillers(Db& db, const std::vector<int>& masters, const std::string& prefix);
int removeFillers(Db& db);

}  // namespace hue

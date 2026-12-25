// HuePnR - process antenna checks and repair.
//
// Metal is built from the bottom up. While a layer is etched, every gate sees the charge collected
// by all metal of that layer that is connected to it through the layers made so far. The check
// follows that order: it joins the shapes of a net layer by layer and compares, for every piece,
// the metal (or cut) area of the layer with the gate area behind it.
#pragma once
#include <string>
#include <vector>

#include "db/db.h"
#include "drt/drt.h"

namespace hue {

struct AntennaViolation {
  int net = -1, layer = -1;
  double ratio = 0, limit = 0;
  double gate = 0, diff = 0;  // um^2
  std::vector<int> pins;      // gates of the piece
};

// nets: only these when given. margin: share of the limits to stay clear of, 0.05 = 5%.
std::vector<AntennaViolation> checkAntennas(const Db& db, const std::vector<int>* nets = nullptr, double margin = 0);
void writeAntennaReport(const Db& db, const std::vector<AntennaViolation>& v, const std::string& file);

struct AntennaOptions {
  int diode = -1;       // macro of the diode cell
  int term = -1;        // its pin
  int iterations = 5;
  int maxDistance = 0;  // dbu between the gate and its diode, 0 = 15 rows
  double margin = 0;    // share of the limits to stay clear of
  DrtOptions route;
};

// Puts diodes next to the gates in the place of fillers, or, where one diode is not enough, makes the net
// change to a higher layer near the gate. Reroutes the nets and returns the number of violations left.
int repairAntennas(Db& db, const AntennaOptions& o);

}  // namespace hue

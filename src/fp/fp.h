// HuePnR - floorplanning: rows, tracks, IO pins, tap cells and the power grid.
#pragma once
#include <regex>
#include <string>
#include <vector>

#include "db/db.h"

namespace hue {

// --- floorplan.cpp
struct FloorplanOptions {
  bool byArea = false;
  Rect die, core;                 // byArea
  double utilization = 0.7;       // otherwise
  double aspect = 1.0;            // height / width
  int space[4] = {0, 0, 0, 0};    // bottom, top, left, right
  std::string site;
};
void initFloorplan(Db& db, const FloorplanOptions& o);
// Values in dbu; negative means "take it from LEF".
void makeTracks(Db& db, int layer, int xOff, int xPitch, int yOff, int yPitch);
void makeAllTracks(Db& db);
// Places a macro so that most of its signal pins sit on routing tracks; it moves by less than a pitch.
void placeMacro(Db& db, int inst, Point at, Orient o);
// Removes the row parts covered by placed macros (plus a halo) and by hard blockages.
void cutRows(Db& db, int haloX, int haloY);
struct TapOptions {
  int distance = 0;
  int tapMaster = -1, endcapMaster = -1;
  int haloX = 0, haloY = 0;
};
void placeTapcells(Db& db, const TapOptions& o);

// --- pins.cpp
struct PinRegion {
  std::vector<int> ports;
  int edge = -1;      // 0 bottom, 1 top, 2 left, 3 right
  int lo = 0, hi = 0;
};
struct PinOptions {
  int horLayer = -1, verLayer = -1;
  int minTracks = 2;
  int cornerAvoid = -1;
  bool random = false;
  std::vector<PinRegion> regions;
  std::vector<PinRegion> exclude;  // parts of the boundary without pins; the ports are not used
};
void placePins(Db& db, const PinOptions& o);
void placeOnePin(Db& db, int port, int layer, Point at, int w, int h);
// Rectangle of a pin of minimum size centred on a track at the die edge.
Rect ioPinShape(const Db& db, int layer, int edge, int pos);

// --- pdn.cpp
struct GlobalConnect { int net; std::regex inst, pin; std::string instStr, pinStr; };
struct PdnStripe {
  int layer = -1;
  int width = 0, pitch = 0, offset = 0, spacing = -1;
  bool followpins = false;
  bool extendToRing = false, extendToBoundary = false;
  bool startPower = false;
  bool snapToTrack = false;
  int count = 0;
};
struct PdnRing {
  int layerH = -1, layerV = -1;
  int widthH = 0, widthV = 0, spaceH = 0, spaceV = 0;
  int off[4] = {0, 0, 0, 0};  // left, bottom, right, top; from the core edge
  bool startPower = false;
};
struct PdnConnect { int bot, top; };
struct PdnGrid {
  std::string name;
  bool macro = false;
  bool startPower = false;
  std::vector<int> pinLayers;
  std::vector<PdnStripe> stripes;
  std::vector<PdnRing> rings;
  std::vector<PdnConnect> connects;
  int halo[4] = {0, 0, 0, 0};
  bool rotated = false, anyOrient = true;
};
struct Pdn {
  int power = -1, ground = -1;
  std::vector<GlobalConnect> gc;
  std::vector<PdnGrid> grids;
  PdnGrid* find(const std::string& n) { for (auto& g : grids) if (g.name == n) return &g; return nullptr; }
};
int powerNet(Db& db, const std::string& name, Use use);
void globalConnect(Db& db, const Pdn& p);
// Hooks up the supply pins of cells that were added after the power grid. Without rules it follows
// what the other cells do.
void connectNewCells(Db& db, const Pdn& p);
Pdn& pdn();  // the settings of this session
void generatePdn(Db& db, const Pdn& p);
// Shorts, opens and unreached followpins of the power nets. Returns the number of problems.
int checkPowerGrid(Db& db, bool verbose);
// A via (or array) that fits into the overlap of two shapes. Returns a via index or -1.
int fitVia(Db& db, int lowLevel, const Rect& low, const Rect& high, Point& at);

}  // namespace hue

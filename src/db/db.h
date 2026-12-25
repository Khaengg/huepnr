// HuePnR - design database: technology, library masters, netlist, physical data.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "util/geom.h"

namespace hue {

enum class LayerType : uint8_t { ROUTING, CUT, MASTERSLICE, OVERLAP, OTHER };
enum class PinDir : uint8_t { INPUT, OUTPUT, INOUT, FEEDTHRU };
enum class Use : uint8_t { SIGNAL, CLOCK, POWER, GROUND, ANALOG, RESET, SCAN, TIEOFF };
const char* useName(Use u);
Use parseUse(const std::string& s);
inline bool isPG(Use u) { return u == Use::POWER || u == Use::GROUND; }

struct EolRule {
  int spacing = 0, eolWidth = 0, within = 0;
  bool par = false, twoEdges = false;
  int parSpace = 0, parWithin = 0;
};
struct RangeRule { int spacing = 0, lo = 0, hi = 0; };
struct EnclosureRule { bool below = true, above = true; int ov1 = 0, ov2 = 0; int minWidth = 0; };

struct Layer {
  std::string name;
  LayerType type = LayerType::OTHER;
  int idx = -1;
  // ROUTING: 1..N from bottom to top. CUT: level of the routing layer below (0 = under the first one).
  int level = 0;
  bool horizontal = true;
  int width = 0, minWidth = 0, maxWidth = 0;
  int pitchX = 0, pitchY = 0, offX = 0, offY = 0;
  int64_t minArea = 0, minEnclosedArea = 0;
  int minStep = 0;
  // Spacing.
  int spacing = 0;                       // default minimum spacing
  std::vector<int> tblPrl, tblWidth;     // PARALLELRUNLENGTH table
  std::vector<std::vector<int>> tblSp;   // [width row][prl column]
  std::vector<RangeRule> ranges;
  std::vector<EolRule> eol;
  int cutAdjSpacing = 0, cutAdjCuts = 0, cutAdjWithin = 0;
  std::vector<EnclosureRule> encl;
  // Electrical.
  double rPerSq = 0;        // ohm/square
  double cArea = 0;         // pF/um^2
  double cEdge = 0;         // pF/um
  double thickness = 0, height = 0;  // um
  double cutRes = 0;        // ohm per cut
  double rPerUm = -1;       // ohm/um override from set_layer_rc
  double cPerUm = -1;       // pF/um override from set_layer_rc
  double dcDensity = 0;     // DCCURRENTDENSITY AVERAGE: mA per um of width, or per cut
  // Antenna (per oxide 1 only).
  double antRatio = 0;                                   // ANTENNAAREARATIO / SIDE
  std::vector<std::pair<double, double>> antDiffPwl;     // allowed ratio versus diffusion area
  bool antSide = false;
  int gdsLayer = -1, gdsType = 0;
  // Estimate capacity: fraction of tracks removed by the user (set_routing_adjustment).
  double adjust = 0;

  bool isRouting() const { return type == LayerType::ROUTING; }
  bool isCut() const { return type == LayerType::CUT; }
  // Pitch between tracks of the preferred direction.
  int pitch() const { return horizontal ? pitchY : pitchX; }
  // Required spacing between a shape of the given width and another shape with the given
  // parallel run length (negative = corner to corner).
  int spacingFor(int w, int prl) const;
  int maxSpacing() const;
};

struct ViaDef {
  std::string name;
  int bot = -1, cut = -1, top = -1;  // layer indices
  std::vector<Rect> botR, cutR, topR;
  Rect botBox, cutBox, topBox;
  bool isDefault = false;
  bool fromDef = false;  // needs a VIAS entry when written to DEF
  double res = 0;        // ohm for the whole via
  // Set for generated vias.
  std::string rule;
  int cutW = 0, cutH = 0, spX = 0, spY = 0, encBx = 0, encBy = 0, encTx = 0, encTy = 0, rows = 0, cols = 0;
  void finish();
};

struct ViaRuleGen {
  std::string name;
  bool isDefault = false;
  int bot = -1, cut = -1, top = -1;
  int encBx = 0, encBy = 0, encTx = 0, encTy = 0;
  Rect cutR;
  int spX = 0, spY = 0;  // centre-to-centre cut pitch
};

struct Site {
  std::string name, cls;
  int w = 0, h = 0;
  bool symX = false, symY = false, symR90 = false;
};

struct LShape { int layer; Rect r; };

struct MTerm {
  std::string name;
  PinDir dir = PinDir::INPUT;
  Use use = Use::SIGNAL;
  std::vector<LShape> shapes;
  double antGate = 0, antDiff = 0;
};

struct Macro {
  std::string name, cls = "CORE", sub;
  int w = 0, h = 0;
  Point origin;  // LEF ORIGIN: where the layout's own (0,0) lies inside the box
  int site = -1;
  bool symX = false, symY = false, symR90 = false;
  std::vector<MTerm> terms;
  std::vector<LShape> obs;
  std::vector<LShape> obsOpen;  // the same without the room that wires need to reach pins next to it
  std::unordered_map<std::string, int> termIdx;
  bool fromLiberty = false;  // no physical view
  bool isCore() const { return cls == "CORE" || cls == "ENDCAP"; }
  bool isBlock() const { return cls == "BLOCK" || cls == "RING" || cls == "COVER"; }
  bool isPad() const { return cls == "PAD"; }
  bool isFiller() const { return sub == "SPACER"; }
  int findTerm(const std::string& n) const {
    auto it = termIdx.find(n);
    return it == termIdx.end() ? -1 : it->second;
  }
};

struct Tech {
  int dbu = 0;  // database units per micron
  int mfgGrid = 0;
  bool obsMinSpacing = true;  // LEF USEMINSPACING OBS: wide obstructions ask for the smallest spacing only
  std::vector<Layer> layers;
  std::vector<int> routing;  // routing[level] -> layer index, routing[0] = -1
  std::vector<int> cuts;     // cuts[level] -> cut layer between routing level and level+1, or -1
  std::vector<ViaDef> vias;
  std::vector<ViaRuleGen> viaRules;
  std::vector<Site> sites;
  std::unordered_map<std::string, int> layerByName, viaByName, siteByName;
  int numRouting() const { return (int)routing.size() - 1; }
  int findLayer(const std::string& n) const {
    auto it = layerByName.find(n);
    return it == layerByName.end() ? -1 : it->second;
  }
  Layer& rl(int level) { return layers[routing[level]]; }
  const Layer& rl(int level) const { return layers[routing[level]]; }
};

enum class PStat : uint8_t { NONE, PLACED, FIXED };
enum class Src : uint8_t { NETLIST, DIST, USER, TIMING };

struct Inst {
  std::string name;
  int macro = -1;
  int x = 0, y = 0;
  Orient o = Orient::N;
  PStat stat = PStat::NONE;
  Src src = Src::NETLIST;
  bool dead = false;
  bool dontTouch = false;
  std::vector<int> pins;  // pin index per macro terminal
};

struct Pin {
  int inst = -1;  // -1 for a port
  int term = -1;  // macro terminal, or port index when inst == -1
  int net = -1;
};

struct Port {
  std::string name;
  PinDir dir = PinDir::INPUT;
  Use use = Use::SIGNAL;
  int pin = -1;
  bool placed = false, fixed = false;
  bool dead = false;
  int layer = -1;   // layer index
  Rect box;         // absolute shape
  std::vector<LShape> extra;  // further absolute shapes (power ports)
  Point loc() const { return box.center(); }
};

struct Wire {          // regular routing, centre line; half-width end extension at both ends
  int layer = -1;
  Point a, b;
  int width = 0;
  Rect rect() const {
    int h = width / 2;
    return Rect(std::min(a.x, b.x) - h, std::min(a.y, b.y) - h, std::max(a.x, b.x) + h, std::max(a.y, b.y) + h);
  }
};
struct WVia { int via = -1; Point p; };
struct Patch { int layer = -1; Rect r; };

struct Guide { int layer = -1; Rect r; };

enum class SKind : uint8_t { RING, STRIPE, FOLLOWPIN, PADRING, OTHER };
struct SWire { int layer = -1; Rect r; SKind kind = SKind::STRIPE; };
struct SVia { int via = -1; Point p; SKind kind = SKind::STRIPE; };

struct Net {
  std::string name;
  Use use = Use::SIGNAL;
  bool special = false;
  bool dead = false;
  bool dontTouch = false;
  std::vector<int> pins;
  // Detailed routing.
  std::vector<Wire> wires;
  std::vector<WVia> vias;
  std::vector<Patch> patches;
  bool routed = false;
  uint64_t routeKey = 0;       // Db::placeKey when the routes were made
  // Global routing.
  std::vector<Guide> guides;
  bool guidesPartial = false;  // the guides cover new pins only, the rest follows the old routes
  // Power routing.
  std::vector<SWire> swires;
  std::vector<SVia> svias;
};

struct Row {
  std::string name;
  int site = -1;
  int x = 0, y = 0;
  Orient o = Orient::N;
  int n = 0, step = 0;
};
struct TrackGrid {
  int layer = -1;
  bool vertical = false;  // true: lines at x = start + k*step
  int start = 0, count = 0, step = 0;
};
struct PlaceBlockage { Rect r; bool soft = false; double maxDensity = 0; int inst = -1; };
struct RouteBlockage { int layer = -1; Rect r; };

class Db {
 public:
  Tech tech;
  std::vector<Macro> macros;
  std::unordered_map<std::string, int> macroByName;

  std::string design;
  bool linked = false;
  Rect die, core;
  std::vector<Inst> insts;
  std::vector<Net> nets;
  std::vector<Pin> pins;
  std::vector<Port> ports;
  std::vector<Row> rows;
  std::vector<TrackGrid> tracks;
  std::vector<PlaceBlockage> pblocks;
  std::vector<RouteBlockage> rblocks;
  std::unordered_map<std::string, int> instByName, netByName, portByName;

  // Changes of connectivity or masters bump this; analysis engines compare it.
  uint64_t netlistRev = 0;
  uint64_t placeRev = 0;
  uint64_t routeRev = 0;

  double toUm(int64_t v) const { return (double)v / tech.dbu; }
  double toUm2(double v) const { return v / tech.dbu / tech.dbu; }
  int toDbu(double um) const { double v = um * tech.dbu; return (int)(v < 0 ? v - 0.5 : v + 0.5); }

  // --- library
  int addMacro(Macro m);
  int findMacro(const std::string& n) const;
  // --- netlist editing
  void clearDesign();
  int addInst(const std::string& name, int macro);
  int addNet(const std::string& name, Use use = Use::SIGNAL);
  int addPort(const std::string& name, PinDir dir);
  void connect(int pin, int net);
  void disconnect(int pin);
  void deleteInst(int inst);
  void deleteNet(int net);
  // Replace the master; terminals are matched by name.
  bool swapMacro(int inst, int macro);
  std::string uniqueInstName(const std::string& prefix);
  std::string uniqueNetName(const std::string& prefix);
  int findInst(const std::string& n) const;
  int findNet(const std::string& n) const;
  void swapNetNames(int a, int b);
  int findPort(const std::string& n) const;
  // "inst/term" or a port name; -1 when missing.
  int findPin(const std::string& n) const;

  // --- geometry
  const Macro& mac(const Inst& i) const { return macros[i.macro]; }
  const Macro& macOf(int inst) const { return macros[insts[inst].macro]; }
  Rect instBox(int inst) const;
  int instW(const Inst& i) const { const Macro& m = mac(i); return orientSwapsXY(i.o) ? m.h : m.w; }
  int instH(const Inst& i) const { const Macro& m = mac(i); return orientSwapsXY(i.o) ? m.w : m.h; }
  Rect termRect(const Inst& i, const Rect& r) const;
  // Centre of the pin shapes; used for wire length and parasitic estimates.
  Point pinLoc(int pin) const;
  void pinShapes(int pin, std::vector<LShape>& out) const;
  bool pinPlaced(int pin) const;

  // --- queries
  std::string pinName(int pin) const;
  PinDir pinDir(int pin) const;       // direction seen from inside the netlist: an input port drives
  bool isDriver(int pin) const;
  Use pinUse(int pin) const;
  int netDriver(int net) const;       // first driving pin or -1
  uint64_t pinKey(int net) const;     // changes with the pins of a net
  uint64_t placeKey(int net) const;   // changes with the pins of a net, their cells or locations
  bool isPGNet(int net) const { return isPG(nets[net].use); }
  int64_t hpwl(int net) const;
  int64_t totalHpwl() const;
  int liveInsts() const;
  int rowHeight() const;
  int siteWidth() const;
  const TrackGrid* prefTracks(int layer) const;  // tracks in the preferred direction
  double coreArea() const;                       // rows that no macro covers, in dbu^2
  bool hasPlacement() const;
  bool hasRoutes() const;
  void clearRoutes(bool keepGuides);

 private:
  std::unordered_map<std::string, int> uniq_;
};

}  // namespace hue

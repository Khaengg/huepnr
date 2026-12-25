// HuePnR - global routing on a 3D tile grid.
//
// Every net first gets a layer-aware pattern route on its Steiner tree (dynamic programming over
// L and Z shapes); nets on overfull edges are then ripped up and rerouted with a maze search.
#pragma once
#include <cstdint>
#include <vector>

#include "db/db.h"
#include "sta/parasitics.h"

namespace hue {

struct GrtOptions {
  int minLevel = 0, maxLevel = 0;        // routing levels, 0 = automatic
  int clkMinLevel = 0, clkMaxLevel = 0;
  int tileTracks = 15;
  int iterations = 12;
  bool verbose = true;
  bool allowOverflow = true;
};

class GlobalRouter {
 public:
  explicit GlobalRouter(Db& db) : db_(db) {}

  struct Seg {              // straight piece between two tiles, or a via stack when l1 != l2
    int16_t x1, y1, x2, y2;
    int8_t l1, l2;
  };
  struct Route { std::vector<Seg> segs; bool ok = false; uint64_t key = 0; };  // key: the pins it connects

  void setup(const GrtOptions& o);       // tiles and capacities from the current layout
  void routeAll();
  void routeNets(const std::vector<int>& nets);  // incremental
  void ripUp(int net);
  void fillGuides();                     // stores the result as guides in the database
  bool ready() const { return nx_ > 0; }

  // Queries.
  int nx() const { return nx_; }
  int ny() const { return ny_; }
  int tile() const { return tile_; }
  int levels() const { return L_; }
  const GrtOptions& options() const { return opt_; }
  Rect tileRect(int x, int y) const;
  int tx(int x) const { return std::max(0, std::min(nx_ - 1, (x - org_.x) / tile_)); }
  int ty(int y) const { return std::max(0, std::min(ny_ - 1, (y - org_.y) / tile_)); }
  const Route& route(int net) const { return routes_[net]; }
  double totalOverflow() const;
  int overflowEdges() const;
  void report() const;
  // Worst demand/capacity ratio of the edges next to each tile, over the layers.
  void congestionMap(std::vector<float>& ratio) const;
  void routabilityMap(std::vector<float>& ratio) const;  // above 1 where detailed routing gets stuck
  void writeMap(const std::string& file) const;  // demand and capacity of every tile and layer
  // Per-net RC tree from pin locations with the layers and the detour of the global route.
  bool buildRc(int net, RcTree& t, const Parasitics& par) const;
  void usage(Crowding& c) const;         // share of the bare tracks in use per tile
  int64_t wireLength(int net) const;     // dbu, from tile centres

 private:
  uint64_t pinKey(int net) const;
  struct Pt { int x, y, lo, hi; };       // tile with the pin levels that have to be reached
  Db& db_;
  GrtOptions opt_;
  Point org_;
  int tile_ = 0, nx_ = 0, ny_ = 0, L_ = 0;
  static constexpr float softW_ = 2.f;   // price of filling a tile, before it is overfull
  std::vector<std::vector<float>> cap_, dem_, hist_;  // [level][y * nx + x]: edge towards +x or +y
  std::vector<char> horiz_;
  std::vector<float> share_;             // part of the tracks kept free per level
  std::vector<Route> routes_;
  std::vector<int> levelLo_;             // unused levels are skipped
  float viaCost_ = 0;
  double overW_ = 1;

  size_t id(int x, int y) const { return (size_t)y * nx_ + x; }
  float edgeCost(int l, size_t e) const;
  void addLocalDemand();
  float wireCost(int l, int x1, int y1, int x2, int y2) const;
  void addRoute(const Route& r, float s);
  bool collect(int net, std::vector<Pt>& p, int& lo, int& hi) const;
  void patternRoute(int net);
  bool mazeRoute(int net, int margin);
  bool overfull(int net) const;
  // maze scratch
  std::vector<float> cost_;
  std::vector<int> prev_;
  std::vector<uint32_t> stamp_;
  uint32_t curStamp_ = 0;
};

}  // namespace hue

// HuePnR - per-net RC trees. kOhm and pF.
#pragma once
#include <functional>
#include <vector>

#include "db/db.h"

namespace hue {

struct RcTree {
  // Node 0 is the driver. parent[i] < i for i > 0.
  std::vector<int> parent;
  std::vector<float> r;  // resistance towards the parent
  std::vector<float> c;  // wire capacitance at the node
  std::vector<int> pinNode;  // parallel to net.pins
  int addNode(int par, double res, double cap) {
    parent.push_back(par);
    r.push_back((float)res);
    c.push_back((float)cap);
    return (int)parent.size() - 1;
  }
  bool empty() const { return parent.empty(); }
  void clear() { parent.clear(); r.clear(); c.clear(); pinNode.clear(); }
  double wireCap() const { double s = 0; for (float x : c) s += x; return s; }
};

// Wire model used before routing.
struct WireRc {
  double r = 0;  // kOhm per micron
  double c = 0;  // pF per micron
};

class Parasitics {
 public:
  enum Mode { ZERO, PLACEMENT, GLOBAL, EXTRACTED };
  explicit Parasitics(Db& db) : db_(db) {}
  Mode mode = ZERO;
  WireRc signal, clock;
  bool userSignal = false, userClock = false;
  // Average of the routing layers, or the layer picked with set_wire_rc.
  void setDefaultWireRc();
  static double layerR(const Layer& L, const Tech& T);  // kOhm/um at default width
  static double layerC(const Layer& L, const Tech& T);  // pF/um
  static double viaR(const Layer& cut);  // kOhm per cut

  // RC tree of a net. Trees are built lazily and cached.
  const RcTree& tree(int net);
  void invalidate(int net) { if (net >= 0 && net < (int)valid_.size()) valid_[net] = 0; }
  void invalidateAll() { std::fill(valid_.begin(), valid_.end(), 0); }
  void setTree(int net, RcTree t);
  // Hook that builds a tree from routes (set by the router or extractor).
  std::function<bool(int, RcTree&)> builder;

 private:
  void estimate(int net, RcTree& t);
  Db& db_;
  std::vector<RcTree> trees_;
  std::vector<char> valid_;
};

}  // namespace hue

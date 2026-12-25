// HuePnR - RC extraction of detailed routes, SPEF output and input.
//
// Every wire piece is cut where its surroundings change: the distance to the next wire on both
// sides and the closest metal below and above. The capacitance per micron of each combination comes
// from a table (OpenRCX rule file) or, without one, from the flat values of the layer.
#pragma once
#include <string>
#include <vector>

#include "db/db.h"
#include "drt/shapes.h"
#include "sta/parasitics.h"

namespace hue {

struct RcRules {
  struct Row { double dist, couple, ground; };  // um, pF/um per side
  int layers = 0;
  bool loaded() const { return layers > 0; }
  void load(const std::string& file);
  // Table for metal m over b (0 = substrate) and under u (0 = nothing above); null when absent.
  const std::vector<Row>* find(int m, int b, int u) const;
  double reach(int m) const { return m < (int)reach_.size() ? reach_[m] : 0; }

 private:
  std::vector<std::vector<Row>> t_;  // [m][b][u]
  std::vector<double> reach_;
  size_t at(int m, int b, int u) const { return ((size_t)m * (layers + 1) + b) * (layers + 1) + u; }
};

class Extractor {
 public:
  explicit Extractor(Db& db) : db_(db) {}
  RcRules rules;
  // Extracts every routed net. Returns the number of nets.
  int run(bool verbose);
  bool tree(int net, RcTree& t) const;  // copy of the extracted tree
  bool valid(int net) const { return net < (int)trees_.size() && !trees_[net].empty(); }
  void clear() { trees_.clear(); couple_.clear(); pins_.clear(); }
  void setTree(int net, RcTree t);
  double coupling(int net) const { return net < (int)couple_.size() ? couple_[net] : 0; }

 private:
  struct Stats { int stray = 0, open = 0; };
  void extractNet(int net, RcTree& t, double& couple, Stats& st) const;
  void wireCap(int net, int layer, Point a, Point b, int width, double& ground, double& couple) const;
  Db& db_;
  LayerShapes shapes_;
  std::vector<RcTree> trees_;
  std::vector<double> couple_;
  std::vector<std::vector<int>> pins_;  // the pins of the net behind the pin nodes of its tree
};

void writeSpef(const Db& db, const Extractor& x, const std::string& file);
// Reads net trees; coupling capacitors are treated as grounded. Returns the number of nets.
int readSpef(const Db& db, const std::string& file, std::vector<std::pair<int, RcTree>>& out);

}  // namespace hue

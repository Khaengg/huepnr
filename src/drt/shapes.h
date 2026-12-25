// HuePnR - flat view of the metal of a design with a bin index per layer.
#pragma once
#include <vector>

#include "db/db.h"

namespace hue {

struct DShape {
  Rect r;
  int net;       // -1: obstruction or unconnected metal
  uint8_t kind;  // DShape::FIXED ...
  int obj;       // instance for cell shapes, port index + 1000000000 for ports, otherwise -1
  enum { FIXED = 0, WIRE = 1, VIA = 2, PATCH = 3, OBS = 4 };
  int ruleWidth() const { return kind == OBS ? 0 : r.minDim(); }  // width for the spacing table
};

// Rectangles of one layer in square bins.
class BinIndex {
 public:
  void build(const Rect& area, int bin, const std::vector<DShape>& s);
  // Calls fn(i) once for every shape whose box touches r.
  template <class F>
  void query(const Rect& r, F&& fn) const {
    if (nx_ == 0) return;
    int x0 = bx(r.lx), x1 = bx(r.hx), y0 = by(r.ly), y1 = by(r.hy);
    for (int y = y0; y <= y1; y++)
      for (int x = x0; x <= x1; x++)
        for (int k = start_[(size_t)y * nx_ + x]; k < start_[(size_t)y * nx_ + x + 1]; k++) {
          int i = item_[k];
          const Rect& q = (*s_)[i].r;
          if (!q.touches(r)) continue;
          // Report a shape only in the first bin shared by both boxes.
          if (std::max(x0, bx(q.lx)) != x || std::max(y0, by(q.ly)) != y) continue;
          fn(i);
        }
  }

 private:
  int bx(int x) const { return std::max(0, std::min(nx_ - 1, (x - org_.x) / bin_)); }
  int by(int y) const { return std::max(0, std::min(ny_ - 1, (y - org_.y) / bin_)); }
  const std::vector<DShape>* s_ = nullptr;
  Point org_;
  int bin_ = 1, nx_ = 0, ny_ = 0;
  std::vector<int> start_, item_;
};

// Shapes per layer index.
struct LayerShapes {
  std::vector<std::vector<DShape>> s;
  std::vector<BinIndex> idx;
  void index(const Db& db);
};

// Cells, ports, power grid and routing blockages.
void collectFixed(const Db& db, LayerShapes& out);
// Wires, vias and patches of the signal routes.
void collectRoutes(const Db& db, LayerShapes& out);
void netShapes(const Db& db, int net, std::vector<std::vector<DShape>>& perLayer);

struct DrcViolation {
  enum Kind : uint8_t { SHORT, SPACING, NOTCH, CUT_SPACING, MIN_AREA, OFF_DIE, MIN_WIDTH, HOLE } kind;
  int layer;
  Rect r;
  int a, b;  // nets, -1 for obstructions
};
const char* drcKindName(DrcViolation::Kind k);

// Places where the union of the shapes is narrower than the minimum width between two inner
// corners. Each result spans the two corners.
void findNecks(const std::vector<Rect>& v, int minWidth, std::vector<Rect>& out);
// Holes in the union of the shapes with less than minArea, each as a list of rectangles.
void findHoles(const std::vector<Rect>& v, int64_t minArea, std::vector<std::vector<Rect>>& out);

bool coveredBy(const Rect& r, const std::vector<Rect>& by);

// Checks the routes against each other and against everything fixed. When nets is given only
// problems that involve one of them are reported.
void checkDrc(const Db& db, const LayerShapes& fixed, const LayerShapes& routes, std::vector<DrcViolation>& out, const std::vector<char>* nets = nullptr);

// Nets whose pins are not connected by their routes; returns the number of open nets.
int checkConnectivity(const Db& db, std::vector<int>* open, bool verbose);

}  // namespace hue

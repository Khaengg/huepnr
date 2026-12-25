// HuePnR - rectilinear Steiner tree heuristics.
#pragma once
#include <vector>

#include "util/geom.h"

namespace hue {

struct SteinerTree {
  std::vector<Point> pts;     // the first npins entries are the input pins (same order)
  std::vector<int> parent;    // tree rooted at node 0; parent[0] = -1
  int npins = 0;
  int64_t length() const;
  // Nodes ordered so that parents come before their children.
  std::vector<int> topoOrder() const;
};

// alpha = 0 gives a minimum-length tree; larger values trade length for shorter source-sink
// paths (Prim-Dijkstra). Node 0 is the source.
SteinerTree steinerTree(const std::vector<Point>& pins, double alpha = 0);

}  // namespace hue

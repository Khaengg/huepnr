// HuePnR - picture of the layout as a PNG file, without a display.
#pragma once
#include <string>
#include <vector>

#include "db/db.h"

namespace hue {

struct ImageOptions {
  std::string file;
  int width = 1600;            // pixels; the height follows the area
  Rect area;                   // empty: the whole die
  std::vector<char> layers;    // per technology layer; empty: all
  bool cells = true, grid = true, routes = true;
  std::vector<int> nets, insts;  // drawn in yellow over a dimmed layout
};

void saveImage(const Db& db, const ImageOptions& o);

}  // namespace hue

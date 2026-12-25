#include "util/geom.h"

#include <set>

namespace hue {

bool parseOrient(const std::string& s, Orient& o) {
  static const std::pair<const char*, Orient> tab[] = {
      {"N", Orient::N},      {"R0", Orient::N},     {"S", Orient::S},    {"R180", Orient::S},
      {"W", Orient::W},      {"R90", Orient::W},    {"E", Orient::E},    {"R270", Orient::E},
      {"FN", Orient::FN},    {"MY", Orient::FN},    {"FS", Orient::FS},  {"MX", Orient::FS},
      {"FW", Orient::FW},    {"MX90", Orient::FW},  {"MXR90", Orient::FW},
      {"FE", Orient::FE},    {"MY90", Orient::FE},  {"MYR90", Orient::FE}};
  for (auto& t : tab)
    if (s == t.first) { o = t.second; return true; }
  return false;
}

std::vector<Rect> polygonToRects(const std::vector<Point>& pts) {
  // Horizontal slab decomposition using the even-odd rule on vertical edges.
  std::vector<Rect> out;
  if (pts.size() < 4) return out;
  std::set<int> ys;
  for (auto& p : pts) ys.insert(p.y);
  std::vector<int> y(ys.begin(), ys.end());
  size_t n = pts.size();
  for (size_t i = 0; i + 1 < y.size(); i++) {
    std::vector<int> xs;
    for (size_t k = 0; k < n; k++) {
      const Point& a = pts[k];
      const Point& b = pts[(k + 1) % n];
      if (a.x != b.x) continue;
      int lo = std::min(a.y, b.y), hi = std::max(a.y, b.y);
      if (lo <= y[i] && hi >= y[i + 1]) xs.push_back(a.x);
    }
    std::sort(xs.begin(), xs.end());
    for (size_t k = 0; k + 1 < xs.size(); k += 2)
      if (xs[k] < xs[k + 1]) out.emplace_back(xs[k], y[i], xs[k + 1], y[i + 1]);
  }
  // Merge vertically adjacent slabs with the same x range.
  std::vector<Rect> merged;
  for (auto& r : out) {
    bool done = false;
    for (auto& m : merged)
      if (m.lx == r.lx && m.hx == r.hx && m.hy == r.ly) { m.hy = r.hy; done = true; break; }
    if (!done) merged.push_back(r);
  }
  return merged;
}

int64_t unionArea(const std::vector<Rect>& rects) {
  if (rects.empty()) return 0;
  if (rects.size() == 1) return rects[0].area();
  std::vector<int> xs;
  for (auto& r : rects) { xs.push_back(r.lx); xs.push_back(r.hx); }
  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
  int64_t total = 0;
  std::vector<std::pair<int, int>> iv;
  for (size_t i = 0; i + 1 < xs.size(); i++) {
    iv.clear();
    for (auto& r : rects)
      if (r.lx <= xs[i] && r.hx >= xs[i + 1]) iv.emplace_back(r.ly, r.hy);
    if (iv.empty()) continue;
    std::sort(iv.begin(), iv.end());
    int64_t len = 0;
    int cs = iv[0].first, ce = iv[0].second;
    for (auto& v : iv) {
      if (v.first > ce) { len += ce - cs; cs = v.first; ce = v.second; }
      else ce = std::max(ce, v.second);
    }
    len += ce - cs;
    total += len * (int64_t)(xs[i + 1] - xs[i]);
  }
  return total;
}

}  // namespace hue

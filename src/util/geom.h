// HuePnR - geometry primitives. All coordinates are integer database units.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace hue {

struct Point {
  int x = 0, y = 0;
  Point() = default;
  Point(int x_, int y_) : x(x_), y(y_) {}
  bool operator==(const Point& o) const { return x == o.x && y == o.y; }
  bool operator!=(const Point& o) const { return !(*this == o); }
  bool operator<(const Point& o) const { return x != o.x ? x < o.x : y < o.y; }
};

inline int64_t manhattan(const Point& a, const Point& b) {
  return std::llabs((int64_t)a.x - b.x) + std::llabs((int64_t)a.y - b.y);
}

struct Rect {
  int lx = 0, ly = 0, hx = 0, hy = 0;
  Rect() = default;
  Rect(int lx_, int ly_, int hx_, int hy_) : lx(lx_), ly(ly_), hx(hx_), hy(hy_) {}
  // An inverted rectangle that any merge() replaces.
  static Rect empty() { return Rect(INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN); }
  bool isEmpty() const { return lx > hx || ly > hy; }
  int w() const { return hx - lx; }
  int h() const { return hy - ly; }
  int minDim() const { return std::min(w(), h()); }
  int maxDim() const { return std::max(w(), h()); }
  int64_t area() const { return (int64_t)w() * h(); }
  Point center() const { return Point((int)(((int64_t)lx + hx) / 2), (int)(((int64_t)ly + hy) / 2)); }
  bool contains(const Point& p) const { return p.x >= lx && p.x <= hx && p.y >= ly && p.y <= hy; }
  bool contains(const Rect& r) const { return r.lx >= lx && r.hx <= hx && r.ly >= ly && r.hy <= hy; }
  // touching counts
  bool touches(const Rect& r) const { return lx <= r.hx && r.lx <= hx && ly <= r.hy && r.ly <= hy; }
  // open interiors overlap
  bool overlaps(const Rect& r) const { return lx < r.hx && r.lx < hx && ly < r.hy && r.ly < hy; }
  Rect intersect(const Rect& r) const {
    return Rect(std::max(lx, r.lx), std::max(ly, r.ly), std::min(hx, r.hx), std::min(hy, r.hy));
  }
  void merge(const Rect& r) {
    lx = std::min(lx, r.lx); ly = std::min(ly, r.ly);
    hx = std::max(hx, r.hx); hy = std::max(hy, r.hy);
  }
  void merge(const Point& p) {
    lx = std::min(lx, p.x); ly = std::min(ly, p.y);
    hx = std::max(hx, p.x); hy = std::max(hy, p.y);
  }
  Rect bloat(int d) const { return Rect(lx - d, ly - d, hx + d, hy + d); }
  Rect bloat(int dx, int dy) const { return Rect(lx - dx, ly - dy, hx + dx, hy + dy); }
  Rect shift(int dx, int dy) const { return Rect(lx + dx, ly + dy, hx + dx, hy + dy); }
  bool operator==(const Rect& o) const { return lx == o.lx && ly == o.ly && hx == o.hx && hy == o.hy; }
  bool operator<(const Rect& o) const {
    if (lx != o.lx) return lx < o.lx;
    if (ly != o.ly) return ly < o.ly;
    if (hx != o.hx) return hx < o.hx;
    return hy < o.hy;
  }
};

// Gap between two rectangles along each axis (0 when they overlap in that axis).
inline int gapX(const Rect& a, const Rect& b) { return std::max(0, std::max(a.lx - b.hx, b.lx - a.hx)); }
inline int gapY(const Rect& a, const Rect& b) { return std::max(0, std::max(a.ly - b.hy, b.ly - a.hy)); }

// LEF/DEF orientations.
enum class Orient : uint8_t { N, S, W, E, FN, FS, FW, FE };

inline const char* orientName(Orient o) {
  static const char* n[] = {"N", "S", "W", "E", "FN", "FS", "FW", "FE"};
  return n[(int)o];
}
// Accepts both DEF names (N, FS, ...) and OpenAccess names (R0, MX, ...).
bool parseOrient(const std::string& s, Orient& o);
inline bool orientSwapsXY(Orient o) {
  return o == Orient::W || o == Orient::E || o == Orient::FW || o == Orient::FE;
}
// Transform a point given in master coordinates (master box w x h) so that the
// placed box has its lower-left corner at (0,0).
inline Point orientPoint(Point p, Orient o, int w, int h) {
  switch (o) {
    case Orient::N: return p;
    case Orient::S: return Point(w - p.x, h - p.y);
    case Orient::FN: return Point(w - p.x, p.y);
    case Orient::FS: return Point(p.x, h - p.y);
    case Orient::W: return Point(h - p.y, p.x);
    case Orient::E: return Point(p.y, w - p.x);
    case Orient::FW: return Point(p.y, p.x);
    case Orient::FE: return Point(h - p.y, w - p.x);
  }
  return p;
}
inline Rect orientRect(const Rect& r, Orient o, int w, int h) {
  Point a = orientPoint(Point(r.lx, r.ly), o, w, h);
  Point b = orientPoint(Point(r.hx, r.hy), o, w, h);
  return Rect(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
}
// Mirror about the vertical axis, keeping the row orientation (N<->FN, FS<->S).
inline Orient flipY(Orient o) {
  switch (o) {
    case Orient::N: return Orient::FN;
    case Orient::FN: return Orient::N;
    case Orient::S: return Orient::FS;
    case Orient::FS: return Orient::S;
    default: return o;
  }
}

// Split a rectilinear polygon (list of vertices) into rectangles.
std::vector<Rect> polygonToRects(const std::vector<Point>& pts);

// Area of the union of a small set of rectangles.
int64_t unionArea(const std::vector<Rect>& rects);

}  // namespace hue

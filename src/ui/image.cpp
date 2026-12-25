#include "ui/image.h"

#include <tcl.h>

#include <algorithm>
#include <cmath>
#include <fstream>

#include "ui/html.h"
#include "util/log.h"

namespace hue {

namespace {

struct Rgb { float r, g, b; };

Rgb hex(unsigned v) { return {(v >> 16 & 255) / 255.f, (v >> 8 & 255) / 255.f, (v & 255) / 255.f}; }

// The same rules as the browser viewer: thin shapes keep one pixel and fade by the share they
// cover, large ones get a hatch and an outline.
class Canvas {
 public:
  Canvas(int w, int h, Rgb bg) : w_(w), h_(h), c_((size_t)w * h, bg) {}

  void rect(double x0, double y0, double x1, double y1, Rgb col, float fill, int pat, float dim, double min = 1) {
    double dx = x1 - x0, dy = y1 - y0;
    float cover = (float)(std::min(1.0, dx / min) * std::min(1.0, dy / min));
    if (dx < min) { x0 -= (min - dx) / 2; x1 = x0 + min; }
    if (dy < min) { y0 -= (min - dy) / 2; y1 = y0 + min; }
    if (x1 <= 0 || y1 <= 0 || x0 >= w_ || y0 >= h_) return;
    double s = std::min(x1 - x0, y1 - y0);
    bool edge = s > 4, hatch = pat > 0 && s > 6;
    int a = std::max(0, (int)std::floor(x0)), b = std::min(w_ - 1, (int)std::ceil(x1) - 1);
    int c = std::max(0, (int)std::floor(y0)), d = std::min(h_ - 1, (int)std::ceil(y1) - 1);
    for (int y = c; y <= d; y++) {
      double ey = std::min<double>(y1, y + 1) - std::max<double>(y0, y);
      for (int x = a; x <= b; x++) {
        double ex = std::min<double>(x1, x + 1) - std::max<double>(x0, x);
        float f = fill;
        if (hatch) f = fill * ((((pat == 1 ? x + y : x - y) % 6) + 6) % 6 < 2 ? 1.5f : 0.55f);
        if (edge && (x < x0 + 1 || x >= x1 - 1 || y < y0 + 1 || y >= y1 - 1)) f = std::max(f, 0.95f);
        f = std::min(f, 1.f) * cover * dim * (float)(ex * ey);
        Rgb& p = c_[(size_t)y * w_ + x];
        p = {p.r + (col.r - p.r) * f, p.g + (col.g - p.g) * f, p.b + (col.b - p.b) * f};
      }
    }
  }

  void write(const std::string& file) const {
    std::string raw;
    raw.reserve((size_t)h_ * (3 * w_ + 1));
    for (int y = h_ - 1; y >= 0; y--) {  // the layout has its origin at the bottom
      raw += (char)1;                    // each byte is stored as the difference to the pixel on its left
      int last[3] = {0, 0, 0};
      for (int x = 0; x < w_; x++) {
        const Rgb& p = c_[(size_t)y * w_ + x];
        const float v[3] = {p.r, p.g, p.b};
        for (int k = 0; k < 3; k++) { int q = std::max(0, std::min(255, (int)std::lround(v[k] * 255))); raw += (char)(q - last[k]); last[k] = q; }
      }
    }
    std::ofstream f(file, std::ios::binary);
    if (!f) fail("GUI", 7, "cannot write %s", file.c_str());
    f << std::string("\x89PNG\r\n\x1a\n", 8);
    auto be = [](uint32_t v) { std::string s(4, 0); for (int i = 0; i < 4; i++) s[i] = (char)(v >> (24 - 8 * i)); return s; };
    auto chunk = [&](const std::string& tag, const std::string& data) {
      std::string s = tag + data;
      f << be((uint32_t)data.size()) << s << be(Tcl_ZlibCRC32(Tcl_ZlibCRC32(0, nullptr, 0), (const unsigned char*)s.data(), (int)s.size()));
    };
    chunk("IHDR", be(w_) + be(h_) + std::string("\x08\x02\x00\x00\x00", 5));
    chunk("IDAT", zlibPack(raw));
    chunk("IEND", "");
    if (!f) fail("GUI", 7, "cannot write %s", file.c_str());
  }

 private:
  int w_, h_;
  std::vector<Rgb> c_;
};

}  // namespace

void saveImage(const Db& db, const ImageOptions& o) {
  const Tech& T = db.tech;
  Rect A = o.area.w() > 0 && o.area.h() > 0 ? o.area : db.die;
  if (A.w() <= 0 || A.h() <= 0) fail("GUI", 8, "there is no floorplan to draw, run initialize_floorplan first");
  const double pad = o.area.w() > 0 ? 0 : 0.015 * A.w();
  const double s = o.width / (A.w() + 2 * pad), ox = A.lx - pad, oy = A.ly - pad;
  const int W = o.width, H = std::max(1, (int)std::lround((A.h() + 2 * pad) * s));
  if (W < 16 || (int64_t)W * H > 100000000) fail("GUI", 9, "a picture of %d x %d pixels is not possible", W, H);
  Canvas cv(W, H, hex(0x0b0d11));
  const bool marked = !o.nets.empty() || !o.insts.empty();
  const float dim = marked ? 0.35f : 1.f;
  auto put = [&](const Rect& r, Rgb c, float fill, int pat, float d, double min = 1) { cv.rect((r.lx - ox) * s, (r.ly - oy) * s, (r.hx - ox) * s, (r.hy - oy) * s, c, fill, pat, d, min); };

  static const unsigned hues[] = {0x338ced, 0xe76624, 0x00a888, 0xd28e05, 0xe24d8b, 0x0aac23, 0x9887ef, 0xeb6263};
  std::vector<Rgb> col(T.layers.size(), hex(0xd7dbe3));
  size_t h = 0;
  for (size_t i = 0; i < T.layers.size(); i++) if (T.layers[i].isRouting()) col[i] = T.layers[i].level == 1 && T.layers[i].name.compare(0, 2, "li") == 0 ? hex(0x8b93a1) : h < 8 ? hex(hues[h++]) : hex(0xc7ccd6);
  auto shown = [&](int l) { return o.layers.empty() || o.layers[l]; };

  put(db.die, hex(0x6d7688), 0, 0, 1);
  if (o.cells) for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat == PStat::NONE) continue;
    const Macro& m = db.mac(I);
    unsigned c = 0x3c4a63;
    if (m.isBlock()) c = 0x33405a;
    else if (m.isFiller()) c = 0x1a1e26;
    else if (m.sub == "WELLTAP" || m.cls == "ENDCAP") c = 0x2b303b;
    else for (size_t t = 0; t < m.terms.size() && t < I.pins.size(); t++) {
      int p = I.pins[t], n = p >= 0 ? db.pins[p].net : -1;
      if (n < 0 || db.nets[n].use != Use::CLOCK) continue;
      c = m.terms[t].dir == PinDir::OUTPUT ? 0xa8487f : c == 0xa8487f ? c : 0x2f6fb0;
    }
    put(db.instBox((int)i), hex(c), 0.62f, 0, dim, 0.7);
  }
  // Shapes by layer, lowest first.
  std::vector<std::vector<Rect>> grid(T.layers.size()), wire(T.layers.size()), hot(T.layers.size());
  std::vector<char> mark(db.nets.size(), 0);
  for (int n : o.nets) mark[n] = 1;
  for (size_t n = 0; n < db.nets.size(); n++) {
    const Net& N = db.nets[n];
    if (N.dead) continue;
    auto& to = mark[n] ? hot : wire;
    auto via = [&](std::vector<std::vector<Rect>>& v, int def, const Point& p) {
      const ViaDef& d = T.vias[def];
      for (auto& r : d.botR) v[d.bot].push_back(r.shift(p.x, p.y));
      for (auto& r : d.cutR) v[d.cut].push_back(r.shift(p.x, p.y));
      for (auto& r : d.topR) v[d.top].push_back(r.shift(p.x, p.y));
    };
    if (o.routes || mark[n]) {
      for (auto& w : N.wires) to[w.layer].push_back(w.rect());
      for (auto& p : N.patches) to[p.layer].push_back(p.r);
      for (auto& v : N.vias) via(to, v.via, v.p);
    }
    if (o.grid || mark[n]) {
      auto& g = mark[n] ? hot : grid;
      for (auto& w : N.swires) g[w.layer].push_back(w.r);
      for (auto& v : N.svias) via(g, v.via, v.p);
    }
  }
  for (size_t l = 0; l < T.layers.size(); l++) {
    if (!shown((int)l)) continue;
    const Layer& L = T.layers[l];
    int pat = L.isRouting() ? (L.horizontal ? 1 : 2) : 0;
    for (auto& r : grid[l]) put(r, col[l], 0.34f, pat, dim);
    for (auto& r : wire[l]) put(r, col[l], L.isRouting() ? 0.6f : 0.85f, pat, dim);
  }
  for (auto& P : db.ports) if (!P.dead && P.placed && !isPG(P.use)) put(P.box, hex(0xffffff), 0.8f, 0, dim, 3);
  for (auto& v : hot) for (auto& r : v) put(r, hex(0xffd34d), 0.9f, 0, 1, 1.6);
  for (int i : o.insts) put(db.instBox(i), hex(0xffd34d), 0.6f, 0, 1, 3);
  cv.write(o.file);
}

}  // namespace hue

// GDSII output. Library cells are copied from their own GDS files, the top level is written from
// the database.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <set>

#include "io/io.h"
#include "util/log.h"

namespace hue {
namespace {

enum Rec : uint8_t {
  HEADER = 0x00, BGNLIB = 0x01, LIBNAME = 0x02, UNITS = 0x03, ENDLIB = 0x04, BGNSTR = 0x05, STRNAME = 0x06, ENDSTR = 0x07,
  BOUNDARY = 0x08, SREF = 0x0A, TEXT = 0x0C, LAYER = 0x0D, DATATYPE = 0x0E, WIDTH = 0x0F, XY = 0x10, ENDEL = 0x11, SNAME = 0x12,
  TEXTTYPE = 0x16, PRESENTATION = 0x17, STRING = 0x19, STRANS = 0x1A, MAG = 0x1B, ANGLE = 0x1C, BGNEXTN = 0x30, ENDEXTN = 0x31
};

double real8(const unsigned char* p) {
  double m = 0;
  for (int i = 1; i < 8; i++) m = m * 256 + p[i];
  m /= 72057594037927936.0;  // 2^56
  return (p[0] & 0x80 ? -m : m) * std::pow(16.0, (p[0] & 0x7f) - 64);
}

class Stream {
 public:
  explicit Stream(const std::string& file) {
    f_ = fopen(file.c_str(), "wb");
    if (!f_) fail("GDS", 1, "cannot write %s", file.c_str());
    buf_.reserve(1 << 20);
  }
  ~Stream() { if (f_) { flush(); fclose(f_); } }
  void raw(const char* p, size_t n) { if (buf_.size() + n > (1 << 20)) flush(); if (n > (1 << 20)) put(p, n); else buf_.append(p, n); }
  void rec(uint8_t t, uint8_t dt, const std::string& d) {
    size_t n = d.size() + (d.size() & 1);
    char h[4] = {(char)((n + 4) >> 8), (char)(n + 4), (char)t, (char)dt};
    raw(h, 4);
    raw(d.data(), d.size());
    if (d.size() & 1) raw("\0", 1);
  }
  void empty(uint8_t t) { rec(t, 0, ""); }
  void i2(uint8_t t, std::initializer_list<int> v, uint8_t dt = 2) {
    std::string d;
    for (int x : v) { d += (char)(x >> 8); d += (char)x; }
    rec(t, dt, d);
  }
  void str(uint8_t t, const std::string& s) { rec(t, 6, s); }
  static void add4(std::string& d, int x) { d += (char)(x >> 24); d += (char)(x >> 16); d += (char)(x >> 8); d += (char)x; }
  static void add8(std::string& d, double v) {
    unsigned char b[8] = {0};
    if (v != 0) {
      bool neg = v < 0;
      v = std::fabs(v);
      int e = 64;
      while (v >= 1) { v /= 16; e++; }
      while (v < 1.0 / 16) { v *= 16; e--; }
      uint64_t m = (uint64_t)std::llround(v * 72057594037927936.0);
      if (m >> 56) { m >>= 4; e++; }
      b[0] = (unsigned char)((neg ? 0x80 : 0) | e);
      for (int i = 7; i >= 1; i--) { b[i] = (unsigned char)m; m >>= 8; }
    }
    d.append((char*)b, 8);
  }
  bool ok() const { return ok_; }

 private:
  void put(const char* p, size_t n) { if (fwrite(p, 1, n, f_) != n) ok_ = false; }
  void flush() { put(buf_.data(), buf_.size()); buf_.clear(); }
  FILE* f_;
  std::string buf_;
  bool ok_ = true;
};

// Structures of one library file.
struct Lib {
  std::string data;
  double meters = 0;  // size of a database unit
  struct Str { size_t b, e; std::vector<std::string> refs; };
  std::map<std::string, Str> strs;
};

void load(Lib& L, const std::string& file) {
  L.data = readFile(file);
  const unsigned char* d = (const unsigned char*)L.data.data();
  size_t n = L.data.size(), start = 0;
  std::string name;
  std::vector<std::string> refs;
  for (size_t i = 0; i + 4 <= n;) {
    size_t len = (size_t)d[i] << 8 | d[i + 1];
    uint8_t t = d[i + 2];
    if (len < 4 || i + len > n) fail("GDS", 2, "%s is not a valid GDS file (bad record at byte %zu)", file.c_str(), i);
    auto text = [&] { std::string s((const char*)d + i + 4, len - 4); while (!s.empty() && s.back() == 0) s.pop_back(); return s; };
    if (t == UNITS && len >= 20) L.meters = real8(d + i + 12);
    else if (t == BGNSTR) { start = i; refs.clear(); }
    else if (t == STRNAME) name = text();
    else if (t == SNAME) refs.push_back(text());
    else if (t == ENDSTR) L.strs[name] = {start, i + len, refs};
    else if (t == ENDLIB) break;
    i += len;
  }
  if (L.meters <= 0) fail("GDS", 3, "%s has no UNITS record", file.c_str());
}

// Copies a structure and converts its coordinates to the units of the output.
void copyStr(Stream& o, const Lib& L, const Lib::Str& s, int num, int den) {
  if (num == den) { o.raw(L.data.data() + s.b, s.e - s.b); return; }
  const unsigned char* d = (const unsigned char*)L.data.data();
  for (size_t i = s.b; i < s.e;) {
    size_t len = (size_t)d[i] << 8 | d[i + 1];
    uint8_t t = d[i + 2];
    if (t == XY || t == WIDTH || t == BGNEXTN || t == ENDEXTN) {
      std::string v;
      for (size_t k = i + 4; k + 4 <= i + len; k += 4) {
        int32_t x = (int32_t)((uint32_t)d[k] << 24 | (uint32_t)d[k + 1] << 16 | (uint32_t)d[k + 2] << 8 | d[k + 3]);
        Stream::add4(v, (int)std::llround((double)x * num / den));
      }
      o.rec(t, d[i + 3], v);
    } else o.raw(L.data.data() + i, len);
    i += len;
  }
}

using LT = std::pair<int, int>;

// Layer map in the style of a stream-out map: "metal1 NET,SPNET,PIN,VIA 11 0", "NAME metal1/PIN 11 0",
// "COMP ALL 235 0"; also accepts the short form "metal1 11 0".
struct LayerMap {
  std::map<std::pair<std::string, std::string>, std::vector<LT>> m;  // (layer, purpose)
  void read(const std::string& file) {
    std::string s = readFile(file);
    size_t i = 0;
    int ln = 0;
    while (i < s.size()) {
      size_t e = s.find('\n', i);
      if (e == std::string::npos) e = s.size();
      std::string l = s.substr(i, e - i);
      i = e + 1;
      ln++;
      size_t h = l.find('#');
      if (h != std::string::npos) l.resize(h);
      std::vector<std::string> w = splitWs(l);
      if (w.empty()) continue;
      if (w.size() == 3) w.insert(w.begin() + 1, "ALL");
      if (w.size() != 4 || w[2].find_first_not_of("0123456789") != std::string::npos || w[3].find_first_not_of("0123456789") != std::string::npos) fail("GDS", 4, "%s line %d: expected \"layer purposes gds_layer gds_type\"", file.c_str(), ln);
      LT v(atoi(w[2].c_str()), atoi(w[3].c_str()));
      if (w[0] == "NAME") { m[{w[1].substr(0, w[1].find('/')), "NAME"}].push_back(v); continue; }
      size_t a = 0;
      while (a <= w[1].size()) {
        size_t b = w[1].find(',', a);
        if (b == std::string::npos) b = w[1].size();
        m[{w[0], w[1].substr(a, b - a)}].push_back(v);
        a = b + 1;
      }
    }
  }
  const std::vector<LT>& get(const std::string& layer, const char* purpose) const {
    static const std::vector<LT> none;
    auto it = m.find({layer, purpose});
    if (it != m.end()) return it->second;
    if (!strcmp(purpose, "NAME")) return get(layer, "PIN");
    it = m.find({layer, "ALL"});
    return it != m.end() ? it->second : none;
  }
};

}  // namespace

void writeGds(const Db& db, const std::string& file, const GdsOptions& opt) {
  const Tech& T = db.tech;
  LayerMap map;
  if (opt.mapFile.empty()) fail("GDS", 5, "a layer map is needed, see write_gds -help");
  map.read(opt.mapFile);
  std::vector<Lib> libs(opt.cellFiles.size());
  for (size_t i = 0; i < libs.size(); i++) load(libs[i], opt.cellFiles[i]);

  // Output units: the finest of the design and the libraries, so that nothing is rounded.
  auto per = [](double meters) { return (int64_t)std::llround(1e-6 / meters); };  // units per micron
  int64_t upm = T.dbu;
  for (auto& L : libs) upm = std::lcm(upm, per(L.meters));
  if (upm > 1000000) fail("GDS", 6, "the units of the GDS libraries do not fit the design");
  int mul = (int)(upm / T.dbu);
  if ((double)std::max(std::abs(db.die.hx), std::abs(db.die.hy)) * mul > 2e9) fail("GDS", 7, "the design is too large for %lld units per micron", (long long)upm);

  Stream o(file);
  o.i2(HEADER, {600});
  // A fixed date keeps the output reproducible.
  auto stamp = [&](uint8_t t) { o.i2(t, {2000, 1, 1, 0, 0, 0, 2000, 1, 1, 0, 0, 0}); };
  stamp(BGNLIB);
  o.str(LIBNAME, "HUEPNR");
  std::string u;
  Stream::add8(u, 1.0 / upm);
  Stream::add8(u, 1.0 / (1e6 * upm));  // not 1e-6 / upm, which is one bit off for 10000 units per micron
  o.rec(UNITS, 5, u);

  // Library cells in use, with everything they refer to.
  std::set<std::string> done, missing;
  std::vector<std::string> todo;
  std::vector<char> used(db.macros.size(), 0);
  for (auto& i : db.insts) if (!i.dead && i.stat != PStat::NONE) used[i.macro] = 1;
  for (size_t m = 0; m < used.size(); m++) if (used[m]) todo.push_back(db.macros[m].name);
  while (!todo.empty()) {
    std::string n = todo.back();
    todo.pop_back();
    if (!done.insert(n).second) continue;
    bool found = false;
    for (size_t i = 0; i < libs.size() && !found; i++) {
      auto it = libs[i].strs.find(n);
      if (it == libs[i].strs.end()) continue;
      int64_t g = std::gcd(upm, per(libs[i].meters));
      copyStr(o, libs[i], it->second, (int)(upm / g), (int)(per(libs[i].meters) / g));
      for (auto& r : it->second.refs) todo.push_back(r);
      found = true;
    }
    if (!found) {
      missing.insert(n);
      stamp(BGNSTR);
      o.str(STRNAME, n);
      o.empty(ENDSTR);
    }
  }
  if (!missing.empty()) warn("GDS", 8, "%zu cells have no layout in the GDS libraries and stay empty, for example %s", missing.size(), missing.begin()->c_str());

  std::set<std::string> unmapped;
  auto pt = [&](std::string& d, int x, int y) { Stream::add4(d, x * mul); Stream::add4(d, y * mul); };
  auto rectOn = [&](const LT& l, const Rect& r) {
    o.empty(BOUNDARY);
    o.i2(LAYER, {l.first});
    o.i2(DATATYPE, {l.second});
    std::string d;
    pt(d, r.lx, r.ly); pt(d, r.hx, r.ly); pt(d, r.hx, r.hy); pt(d, r.lx, r.hy); pt(d, r.lx, r.ly);
    o.rec(XY, 3, d);
    o.empty(ENDEL);
  };
  auto shape = [&](int layer, const Rect& r, const char* purpose) {
    auto& v = map.get(T.layers[layer].name, purpose);
    if (v.empty()) unmapped.insert(T.layers[layer].name);
    for (auto& l : v) rectOn(l, r);
  };
  auto sref = [&](const std::string& n, Point p, int trans, double angle) {
    o.empty(SREF);
    o.str(SNAME, n);
    if (trans || angle != 0) {
      o.i2(STRANS, {trans}, 1);
      if (angle != 0) { std::string a; Stream::add8(a, angle); o.rec(ANGLE, 5, a); }
    }
    std::string d;
    pt(d, p.x, p.y);
    o.rec(XY, 3, d);
    o.empty(ENDEL);
  };

  // One structure per via.
  std::vector<char> viaUsed(T.vias.size(), 0);
  for (auto& n : db.nets) if (!n.dead) { for (auto& v : n.vias) viaUsed[v.via] = 1; for (auto& v : n.svias) viaUsed[v.via] = 1; }
  for (size_t i = 0; i < viaUsed.size(); i++) {
    if (!viaUsed[i]) continue;
    const ViaDef& v = T.vias[i];
    stamp(BGNSTR);
    o.str(STRNAME, "VIA_" + v.name);
    for (auto& r : v.botR) shape(v.bot, r, "VIA");
    for (auto& r : v.cutR) shape(v.cut, r, "VIA");
    for (auto& r : v.topR) shape(v.top, r, "VIA");
    o.empty(ENDSTR);
  }

  stamp(BGNSTR);
  o.str(STRNAME, db.design);
  for (auto& l : map.get("COMP", "ALL")) rectOn(l, db.die);
  size_t cells = 0;
  for (auto& i : db.insts) {
    if (i.dead || i.stat == PStat::NONE) continue;
    const Macro& m = db.mac(i);
    static const struct { int trans; double angle; } tr[] = {{0, 0}, {0, 180}, {0, 90}, {0, 270}, {0x8000, 180}, {0x8000, 0}, {0x8000, 90}, {0x8000, 270}};
    Point p = orientPoint(m.origin, i.o, m.w, m.h);
    sref(m.name, Point(i.x + p.x, i.y + p.y), tr[(int)i.o].trans, tr[(int)i.o].angle);
    cells++;
  }
  for (auto& n : db.nets) {
    if (n.dead) continue;
    for (auto& w : n.wires) shape(w.layer, w.rect(), "NET");
    for (auto& p : n.patches) shape(p.layer, p.r, "NET");
    for (auto& v : n.vias) sref("VIA_" + T.vias[v.via].name, v.p, 0, 0);
    for (auto& w : n.swires) shape(w.layer, w.r, "SPNET");
    for (auto& v : n.svias) sref("VIA_" + T.vias[v.via].name, v.p, 0, 0);
  }
  auto label = [&](int layer, Point p, const std::string& s) {
    for (auto& l : map.get(T.layers[layer].name, "NAME")) {
      o.empty(TEXT);
      o.i2(LAYER, {l.first});
      o.i2(TEXTTYPE, {l.second});
      o.i2(PRESENTATION, {5}, 1);
      std::string d;
      pt(d, p.x, p.y);
      o.rec(XY, 3, d);
      o.str(STRING, s);
      o.empty(ENDEL);
    }
  };
  for (auto& p : db.ports) {
    if (p.dead || !p.placed || p.layer < 0) continue;
    auto both = [&](int l, const Rect& r) {
      shape(l, r, "NET");
      if (map.get(T.layers[l].name, "PIN") != map.get(T.layers[l].name, "NET")) shape(l, r, "PIN");
    };
    both(p.layer, p.box);
    for (auto& e : p.extra) both(e.layer, e.r);
    label(p.layer, p.box.center(), p.name);
  }
  o.empty(ENDSTR);
  o.empty(ENDLIB);
  if (!unmapped.empty()) warn("GDS", 9, "layers without an entry in the layer map: %s", std::accumulate(unmapped.begin(), unmapped.end(), std::string(), [](const std::string& a, const std::string& b) { return a.empty() ? b : a + " " + b; }).c_str());
  info("GDS", 10, "wrote %zu cells and %d nets to %s (%lld units per micron)", cells, (int)db.nets.size(), file.c_str(), (long long)upm);
}

}  // namespace hue

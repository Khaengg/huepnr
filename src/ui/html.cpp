#include "ui/html.h"

#include <tcl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>

#include "util/log.h"

namespace hue {

static const char* kPage =
#include "viewer.inc"
    ;

std::string zlibPack(const std::string& s) {
  Tcl_Obj* in = Tcl_NewByteArrayObj((const unsigned char*)s.data(), (int)s.size());
  Tcl_IncrRefCount(in);
  Tcl_Interp* ip = Tcl_CreateInterp();
  if (Tcl_ZlibDeflate(ip, TCL_ZLIB_FORMAT_ZLIB, in, 8, nullptr) != TCL_OK) fail("GUI", 1, "compression failed: %s", Tcl_GetStringResult(ip));
  int n = 0;
  const unsigned char* p = Tcl_GetByteArrayFromObj(Tcl_GetObjResult(ip), &n);
  std::string r((const char*)p, n);
  Tcl_DecrRefCount(in);
  Tcl_DeleteInterp(ip);
  return r;
}

std::string base64(const std::string& s) {
  static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string r;
  r.reserve(s.size() / 3 * 4 + 8);
  for (size_t i = 0; i < s.size(); i += 3) {
    uint32_t v = (uint8_t)s[i] << 16 | (i + 1 < s.size() ? (uint8_t)s[i + 1] << 8 : 0) | (i + 2 < s.size() ? (uint8_t)s[i + 2] : 0);
    r += k[v >> 18];
    r += k[v >> 12 & 63];
    r += i + 1 < s.size() ? k[v >> 6 & 63] : '=';
    r += i + 2 < s.size() ? k[v & 63] : '=';
  }
  return r;
}

namespace {

std::string quote(const std::string& s) {
  std::string r = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') { r += '\\'; r += (char)c; }
    else if (c < 32) r += strf("\\u%04x", c);
    else r += (char)c;
  }
  return r + "\"";
}

std::string num(double v, int digits = 6) {
  if (!std::isfinite(v) || std::fabs(v) > 1e20) return "null";
  std::string s = strf("%.*g", digits, v);
  return s;
}

// Columns of integers, each written as zigzag varints. Neighbouring values are close, so most
// numbers take one or two bytes before compression.
class Blob {
 public:
  void col(const std::string& name, const std::vector<int>& v, bool delta) {
    begin(name, v.size());
    int64_t last = 0;
    for (int x : v) {
      int64_t d = delta ? (int64_t)x - last : x;
      last = x;
      uint64_t u = d < 0 ? ((uint64_t)(-d) << 1) - 1 : (uint64_t)d << 1;
      while (u > 127) { data += (char)(u | 128); u >>= 7; }
      data += (char)u;
    }
    end();
  }
  void text(const std::string& name, const std::vector<const std::string*>& v) {
    begin(name, v.size());
    for (size_t i = 0; i < v.size(); i++) { if (i) data += '\n'; data += *v[i]; }
    end();
  }
  std::string index;
  std::string data;

 private:
  void begin(const std::string& name, size_t n) {
    index += strf("%s%s:[%zu,%zu,", index.empty() ? "" : ",", quote(name).c_str(), data.size(), n);
  }
  void end() { index += strf("%zu]", data.size()); }
};

struct RectCols {
  std::vector<int> n, x, y, w, h;
  void add(int net, const Rect& r) { n.push_back(net); x.push_back(r.lx); y.push_back(r.ly); w.push_back(r.w()); h.push_back(r.h()); }
  void write(Blob& b, const std::string& p) const {
    if (n.empty()) return;
    b.col(p + "n", n, true); b.col(p + "x", x, true); b.col(p + "y", y, true); b.col(p + "w", w, false); b.col(p + "h", h, false);
  }
};

std::string rectJson(int layer, const Rect& r) { return strf("[%d,%d,%d,%d,%d]", layer, r.lx, r.ly, r.hx, r.hy); }

// Groups shown in the page: 0 logic, 1 register, 2 buffer, 3 clock, 4 filler, 5 tap and end cap,
// 6 tie, 7 antenna diode, 8 macro, 9 pad.
int cellKind(const Macro& m, const LibCell* lc) {
  if (m.isBlock()) return 8;
  if (m.isPad()) return 9;
  if (m.isFiller()) return 4;
  if (m.sub == "WELLTAP" || m.cls == "ENDCAP") return 5;
  if (m.sub == "ANTENNACELL") return 7;
  if (m.sub == "TIEHIGH" || m.sub == "TIELOW") return 6;
  if (lc && lc->isMacro) return 8;
  if (lc && lc->isSeq()) return 1;
  if (lc && (lc->isBuf || lc->isInv)) return 2;
  if (lc && lc->arcs.empty()) {
    bool in = false, sig = false;
    for (auto& t : m.terms) if (!isPG(t.use)) { sig = true; if (t.dir != PinDir::OUTPUT) in = true; }
    if (sig && !in) return 6;
    if (sig) return 7;
    return 5;
  }
  if (!lc) { for (auto& t : m.terms) if (!isPG(t.use)) return 0; return 4; }
  return 0;
}

}  // namespace

size_t writeHtml(Db& db, Sta& sta, const GlobalRouter& grt, const HtmlOptions& o) {
  const Tech& T = db.tech;
  if (!db.linked) fail("GUI", 2, "there is no design to show, run link_design or read_def first");
  const bool timed = sta.hasLib();
  Blob B;
  std::string J = "{";
  auto rect = [](const Rect& r) { return strf("[%d,%d,%d,%d]", r.lx, r.ly, r.hx, r.hy); };
  J += "\"design\":" + quote(db.design) + ",\"title\":" + quote(o.title.empty() ? db.design : o.title);
  J += strf(",\"dbu\":%d,\"die\":", T.dbu) + rect(db.die) + ",\"core\":" + rect(db.core) + strf(",\"row\":%d,\"site\":%d", db.rows.empty() ? 0 : db.rowHeight(), db.rows.empty() ? 0 : db.siteWidth());

  // Layers.
  J += ",\"layers\":[";
  for (size_t i = 0; i < T.layers.size(); i++) {
    const Layer& L = T.layers[i];
    const TrackGrid* tg = L.isRouting() ? db.prefTracks((int)i) : nullptr;
    J += strf("%s{\"n\":%s,\"t\":%d,\"l\":%d,\"h\":%d,\"p\":%d,\"w\":%d}", i ? "," : "", quote(L.name).c_str(), L.isRouting() ? 1 : L.isCut() ? 2 : 0, L.level, L.horizontal ? 1 : 0, tg ? tg->step : L.pitch(), L.width);
  }
  J += "]";

  // Masters in use.
  std::vector<int> mid(db.macros.size(), -1), used;
  for (auto& I : db.insts) if (!I.dead && mid[I.macro] < 0) { mid[I.macro] = (int)used.size(); used.push_back(I.macro); }
  J += ",\"masters\":[";
  for (size_t k = 0; k < used.size(); k++) {
    const Macro& m = db.macros[used[k]];
    const LibCell* lc = timed ? sta.cellOfMacro(used[k]) : nullptr;
    J += strf("%s{\"n\":%s,\"w\":%d,\"h\":%d,\"k\":%d,\"p\":[", k ? "," : "", quote(m.name).c_str(), m.w, m.h, cellKind(m, lc));
    bool first = true;
    for (auto& t : m.terms) {
      J += strf("%s[%s,%d,%d", first ? "" : ",", quote(t.name).c_str(), (int)t.dir, isPG(t.use) ? 1 : 0);
      first = false;
      for (auto& s : t.shapes) J += "," + rectJson(s.layer, s.r);
      J += "]";
    }
    J += "],\"o\":[";
    first = true;
    for (auto& s : m.obs) { J += (first ? "" : ",") + rectJson(s.layer, s.r); first = false; }
    J += "]}";
  }
  J += "]";

  // Nets.
  std::vector<int> nid(db.nets.size(), -1), nuse;
  std::vector<const std::string*> names;
  for (size_t n = 0; n < db.nets.size(); n++) if (!db.nets[n].dead) { nid[n] = (int)names.size(); names.push_back(&db.nets[n].name); nuse.push_back((int)db.nets[n].use); }
  B.text("nn", names);
  B.col("nu", nuse, false);

  // Instances.
  std::vector<int> iid(db.insts.size(), -1), im, ix, iy, io, is, ip, isl;
  names.clear();
  if (timed) sta.updateRequired();
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead) continue;
    iid[i] = (int)names.size();
    names.push_back(&I.name);
    im.push_back(mid[I.macro]);
    ix.push_back(I.x); iy.push_back(I.y);
    io.push_back((int)I.o | (I.stat == PStat::NONE ? 8 : 0) | (I.stat == PStat::FIXED ? 16 : 0));
    is.push_back((int)I.src);
    const Macro& m = db.mac(I);
    float s = 1e30f;
    for (size_t t = 0; t < m.terms.size(); t++) {
      if (isPG(m.terms[t].use)) continue;
      int p = t < I.pins.size() ? I.pins[t] : -1;
      ip.push_back(p >= 0 && db.pins[p].net >= 0 ? nid[db.pins[p].net] + 1 : 0);
      if (timed && p >= 0) { float q = sta.pinSlack(p, MAX); if (std::fabs(q) < 1e10f) s = std::min(s, q); }
    }
    isl.push_back(s < 1e29f ? (int)std::lround(s * 1000) : 1 << 30);
  }
  B.text("in", names);
  B.col("im", im, false); B.col("ix", ix, true); B.col("iy", iy, true); B.col("io", io, false); B.col("is", is, false); B.col("ip", ip, false);
  if (timed) B.col("sl", isl, false);

  // Ports.
  J += ",\"ports\":[";
  bool first = true;
  std::vector<int> portId(db.ports.size(), -1);
  int np = 0;
  for (size_t i = 0; i < db.ports.size(); i++) {
    const Port& P = db.ports[i];
    if (P.dead) continue;
    portId[i] = np++;
    int net = P.pin >= 0 && db.pins[P.pin].net >= 0 ? nid[db.pins[P.pin].net] : -1;
    J += strf("%s[%s,%d,%d,%d,%d,%d,%d,%d]", first ? "" : ",", quote(P.name).c_str(), (int)P.dir, net, P.placed ? P.layer : -1, P.box.lx, P.box.ly, P.box.hx, P.box.hy);
    first = false;
  }
  J += "]";

  // Routes and power grid.
  std::vector<RectCols> wires(T.layers.size()), grid(T.layers.size());
  std::vector<int> vid(T.vias.size(), -1), vused;
  std::vector<int> vd[2], vn[2], vx[2], vy[2];
  auto via = [&](int k, int def, const Point& p, int net) {
    if (vid[def] < 0) { vid[def] = (int)vused.size(); vused.push_back(def); }
    vd[k].push_back(vid[def]); vx[k].push_back(p.x); vy[k].push_back(p.y); vn[k].push_back(net);
  };
  double wireUm = 0;
  int64_t nvia = 0;
  for (size_t n = 0; n < db.nets.size(); n++) {
    const Net& N = db.nets[n];
    if (N.dead) continue;
    for (auto& w : N.wires) { wires[w.layer].add(nid[n], w.rect()); wireUm += db.toUm(manhattan(w.a, w.b)); }
    for (auto& p : N.patches) wires[p.layer].add(nid[n], p.r);
    for (auto& v : N.vias) via(0, v.via, v.p, nid[n]);
    nvia += (int64_t)N.vias.size();
    for (auto& w : N.swires) grid[w.layer].add(nid[n], w.r);
    for (auto& v : N.svias) via(1, v.via, v.p, nid[n]);
  }
  for (size_t l = 0; l < T.layers.size(); l++) { wires[l].write(B, strf("w%zu", l)); grid[l].write(B, strf("g%zu", l)); }
  for (int k = 0; k < 2; k++) {
    const char* p = k ? "gv" : "wv";
    if (vd[k].empty()) continue;
    B.col(std::string(p) + "d", vd[k], false); B.col(std::string(p) + "x", vx[k], true); B.col(std::string(p) + "y", vy[k], true); B.col(std::string(p) + "n", vn[k], true);
  }
  J += ",\"vias\":[";
  for (size_t k = 0; k < vused.size(); k++) {
    const ViaDef& d = T.vias[vused[k]];
    J += strf("%s{\"n\":%s,\"c\":%d,\"r\":[", k ? "," : "", quote(d.name).c_str(), d.cut);
    first = true;
    auto put = [&](int l, const std::vector<Rect>& v) { for (auto& r : v) { J += (first ? "" : ",") + rectJson(l, r); first = false; } };
    put(d.bot, d.botR); put(d.cut, d.cutR); put(d.top, d.topR);
    J += "]}";
  }
  J += "]";

  // Usage of the routing tiles from the last global route.
  if (grt.ready() && grt.nx() > 1) {
    std::vector<float> r;
    grt.congestionMap(r);
    std::vector<int> q(r.size());
    for (size_t i = 0; i < r.size(); i++) q[i] = (int)std::lround(std::min(9.f, r[i]) * 1000);
    B.col("cg", q, false);
    Rect a = grt.tileRect(0, 0);
    J += strf(",\"grt\":[%d,%d,%d,%d,%d]", grt.nx(), grt.ny(), a.lx, a.ly, a.w());
  }

  // Voltage drop per cell.
  if (o.ir && !o.ir->empty()) {
    J += ",\"ir\":[";
    int k = 0;
    for (auto& e : *o.ir) {
      std::vector<int> d;
      for (size_t i = 0; i < db.insts.size(); i++) if (iid[i] >= 0) d.push_back(i < e.second.size() && e.second[i] >= 0 ? (int)std::lround(e.second[i] * 1e6) : -1);
      B.col(strf("ir%d", k), d, true);
      J += (k ? "," : "") + quote(e.first);
      k++;
    }
    J += "]";
  }

  // Timing.
  if (timed) {
    const double tu = 1;  // ns in the page
    J += ",\"clocks\":[";
    first = true;
    for (size_t c = 0; c < sta.sdc.clocks.size(); c++) {
      const auto& C = sta.sdc.clocks[c];
      double lo = 1e30, hi = -1e30;
      int cnt = 0;
      if (!C.pins.empty()) for (size_t p = 0; p < db.pins.size(); p++) {
        if (db.pins[p].inst < 0 || db.pins[p].net < 0 || db.insts[db.pins[p].inst].dead || !sta.isRegClk((int)p) || sta.clockOfPin((int)p) != (int)c) continue;
        double a = sta.clockArrival((int)p);
        lo = std::min(lo, a); hi = std::max(hi, a);
        cnt++;
      }
      J += strf("%s{\"n\":%s,\"t\":%s,\"k\":%d,\"a\":%s,\"b\":%s}", first ? "" : ",", quote(C.name).c_str(), num(C.period).c_str(), cnt, cnt ? num(lo).c_str() : "null", cnt ? num(hi).c_str() : "null");
      first = false;
    }
    J += "]";
    for (int mm : {MAX, MIN}) {
      std::vector<int> s;
      for (int p : sta.endpoints()) { float v = sta.endSlack(p, mm); if (std::fabs(v) < 1e10f) s.push_back((int)std::lround(v * 1000)); }
      std::sort(s.begin(), s.end());
      B.col(mm == MAX ? "es" : "eh", s, true);
    }
    auto pinRef = [&](int p) {
      const Pin& P = db.pins[p];
      return P.inst < 0 ? strf("-1,%d", portId[P.term]) : strf("%d,%d", iid[P.inst], P.term);
    };
    J += ",\"paths\":[";
    first = true;
    for (int mm : {MAX, MIN}) {
      for (auto& p : sta.findPaths(mm, o.paths, 1e30)) {
        if (p.endPin < 0) continue;
        size_t launch = 0;
        while (launch < p.points.size() && p.points[launch].isClk) launch++;
        J += strf("%s{\"m\":%d,\"s\":%s,\"a\":%s,\"r\":%s,\"g\":%s,\"ck\":%s,\"lt\":%s,\"ct\":%s,\"cl\":%s,\"su\":%s,\"un\":%s,\"cr\":%s,\"cn\":%s,\"id\":%s,\"n\":%zu", first ? "" : ",", mm == MAX ? 0 : 1, num(p.slack).c_str(), num(p.arrival).c_str(),
                  num(p.required).c_str(), quote(sta.pathClass(p)).c_str(), quote(p.group).c_str(), num(p.launchTime).c_str(), num(p.captureTime).c_str(), num(p.captureLatency).c_str(), num(p.check).c_str(), num(p.uncertainty).c_str(),
                  num(p.crpr).c_str(), quote(p.checkName).c_str(), num(p.inputDelay).c_str(), launch);
        first = false;
        auto pts = [&](const char* key, const std::vector<PathPoint>& v) {
          J += strf(",\"%s\":[", key);
          for (size_t i = 0; i < v.size(); i++) {
            const PathPoint& q = v[i];
            J += strf("%s[%s,%d,%s,%s,%s,%d,%d]", i ? "," : "", pinRef(q.pin).c_str(), q.rf, num(q.arrival * tu, 5).c_str(), num(q.slew, 4).c_str(), num(q.cap, 4).c_str(), q.fanout, q.cellArc ? 1 : 0);
          }
          J += "]";
        };
        pts("p", p.points);
        pts("c", p.clkPoints);
        J += "}";
      }
    }
    J += "]";
    J += strf(",\"wns\":%s,\"tns\":%s,\"nve\":%d,\"whs\":%s,\"ths\":%s,\"nhe\":%d", num(sta.worstSlack(MAX)).c_str(), num(sta.tns(MAX)).c_str(), sta.violations(MAX), num(sta.worstSlack(MIN)).c_str(), num(sta.tns(MIN)).c_str(), sta.violations(MIN));
  }
  J += strf(",\"wire\":%s,\"nvia\":%lld", num(wireUm, 9).c_str(), (long long)nvia);
  J += ",\"metrics\":{";
  first = true;
  for (auto& m : metrics()) { J += (first ? "" : ",") + quote(m.first) + ":" + m.second; first = false; }
  J += "}";
  J += ",\"sec\":{" + B.index + "}}";

  uint32_t n = (uint32_t)J.size();
  std::string raw(4, 0);
  for (int i = 0; i < 4; i++) raw[i] = (char)(n >> (8 * i));
  raw += J;
  raw += B.data;
  std::string page = kPage;
  if (!o.page.empty()) {
    std::ifstream f(o.page);
    if (!f) fail("GUI", 3, "cannot read %s", o.page.c_str());
    std::stringstream ss;
    ss << f.rdbuf();
    page = ss.str();
  }
  auto fill = [&](const std::string& key, const std::string& val) {
    size_t p = page.find(key);
    if (p == std::string::npos) fail("GUI", 4, "the page has no place for %s", key.c_str());
    page.replace(p, key.size(), val);
  };
  std::string safe;
  for (char c : (o.title.empty() ? db.design : o.title)) if (c == '<') safe += "&lt;"; else if (c == '&') safe += "&amp;"; else safe += c;
  fill("@TITLE@", safe);
  fill("@DATA@", base64(zlibPack(raw)));
  std::ofstream f(o.file, std::ios::binary);
  if (!f) fail("GUI", 5, "cannot write %s", o.file.c_str());
  f << page;
  f.close();
  if (!f) fail("GUI", 5, "cannot write %s", o.file.c_str());
  return page.size();
}

}  // namespace hue

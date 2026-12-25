// HuePnR - DEF 5.8 reader and writer.
#include <cmath>
#include <map>

#include "io/io.h"
#include "io/lexer.h"

namespace hue {
namespace {

Point rotRel(Point p, Orient o) {  // rotation about the origin
  switch (o) {
    case Orient::N: return p;
    case Orient::S: return Point(-p.x, -p.y);
    case Orient::W: return Point(-p.y, p.x);
    case Orient::E: return Point(p.y, -p.x);
    case Orient::FN: return Point(-p.x, p.y);
    case Orient::FS: return Point(p.x, -p.y);
    case Orient::FW: return Point(p.y, p.x);
    case Orient::FE: return Point(-p.y, -p.x);
  }
  return p;
}
Rect rotRel(const Rect& r, Orient o) {
  Point a = rotRel(Point(r.lx, r.ly), o), b = rotRel(Point(r.hx, r.hy), o);
  return Rect(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
}

std::string unesc(const std::string& s) {
  if (s.find('\\') == std::string::npos) return s;
  std::string r;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '\\' && i + 1 < s.size()) i++;
    r += s[i];
  }
  return r;
}

class DefReader {
 public:
  DefReader(Db& db, const std::string& file, bool fpOnly) : db_(db), t_(db.tech), lx_(readFile(file), file, "DEF"), fp_(fpOnly) {}

  void run() {
    if (t_.layers.empty()) fail("DEF", 2, "read the technology LEF before reading a DEF file");
    create_ = !db_.linked;
    if (create_) db_.clearDesign();
    else {
      db_.rows.clear();
      db_.tracks.clear();
      if (!fp_) db_.clearRoutes(false);
    }
    while (!lx_.eof()) {
      std::string k = lx_.str();
      if (k == "DESIGN") { std::string n = lx_.str(); if (create_) db_.design = n; lx_.skipStmt(); }
      else if (k == "UNITS") {
        lx_.expect("DISTANCE"); lx_.expect("MICRONS");
        double u = lx_.num();
        scale_ = t_.dbu / u;
        lx_.skipStmt();
      } else if (k == "DIEAREA") {
        Rect b = Rect::empty();
        while (lx_.peek() == "(") b.merge(pt());
        db_.die = b;
        lx_.skipStmt();
      } else if (k == "ROW") row();
      else if (k == "TRACKS") track();
      else if (k == "VIAS") { lx_.skipStmt(); while (lx_.accept("-")) via(); end("VIAS"); }
      else if (k == "COMPONENTS") { lx_.skipStmt(); while (lx_.accept("-")) component(); end("COMPONENTS"); }
      else if (k == "PINS") { lx_.skipStmt(); while (lx_.accept("-")) pin(); end("PINS"); }
      else if (k == "BLOCKAGES") { db_.pblocks.clear(); db_.rblocks.clear(); lx_.skipStmt(); while (lx_.accept("-")) blockage(); end("BLOCKAGES"); }
      else if (k == "SPECIALNETS") { lx_.skipStmt(); while (lx_.accept("-")) net(true); end("SPECIALNETS"); }
      else if (k == "NETS") { lx_.skipStmt(); while (lx_.accept("-")) net(false); end("NETS"); }
      else if (k == "PROPERTYDEFINITIONS" || k == "REGIONS" || k == "GROUPS" || k == "FILLS" || k == "NONDEFAULTRULES" ||
               k == "PINPROPERTIES" || k == "STYLES" || k == "SCANCHAINS" || k == "SLOTS") {
        while (!(lx_.str() == "END" && lx_.accept(k.c_str()))) if (lx_.eof()) break;
      } else if (k == "END") { if (lx_.accept("DESIGN")) break; }
      else if (k == "BEGINEXT") { while (lx_.str() != "ENDEXT") {} }
      else lx_.skipStmt();
    }
    if (!db_.rows.empty()) {
      Rect c = Rect::empty();
      for (auto& r : db_.rows) c.merge(Rect(r.x, r.y, r.x + r.n * r.step, r.y + t_.sites[r.site].h));
      db_.core = c;
    } else db_.core = db_.die;
    if (create_) db_.linked = true;
    for (size_t n = 0; n < db_.nets.size(); n++) if (db_.nets[n].routed) db_.nets[n].routeKey = db_.placeKey((int)n);
    db_.placeRev++; db_.routeRev++; db_.netlistRev++;
  }
  int nComp = 0, nNet = 0, nPin = 0;
  int otherExt_ = 0;  // wires whose ends do not extend by half of the width

 private:
  Db& db_;
  Tech& t_;
  Lexer lx_;
  bool fp_, create_ = true;
  double scale_ = 1;

  int c(double v) { return (int)std::lround(v * scale_); }
  Point pt() {
    lx_.expect("(");
    int x = c(lx_.num()), y = c(lx_.num());
    lx_.expect(")");
    return Point(x, y);
  }
  Rect rc() {
    Point a = pt(), b = pt();
    return Rect(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
  }
  void end(const char* w) { lx_.expect("END"); lx_.expect(w); }
  int layerRef() {
    std::string n = lx_.str();
    int id = t_.findLayer(n);
    if (id < 0) lx_.err("unknown layer " + n);
    return id;
  }

  void row() {
    Row r;
    r.name = lx_.str();
    std::string s = lx_.str();
    auto it = t_.siteByName.find(s);
    if (it == t_.siteByName.end()) lx_.err("unknown site " + s);
    r.site = it->second;
    r.x = c(lx_.num());
    r.y = c(lx_.num());
    parseOrient(lx_.str(), r.o);
    r.n = 1;
    r.step = t_.sites[r.site].w;
    if (lx_.accept("DO")) {
      int nx = (int)lx_.integer();
      lx_.expect("BY");
      lx_.integer();
      r.n = nx;
      if (lx_.accept("STEP")) { int sx = c(lx_.num()); lx_.num(); if (sx > 0) r.step = sx; }
    }
    lx_.skipStmt();
    db_.rows.push_back(r);
  }
  void track() {
    TrackGrid g;
    g.vertical = lx_.str() == "X";
    g.start = c(lx_.num());
    lx_.expect("DO"); g.count = (int)lx_.integer();
    lx_.expect("STEP"); g.step = c(lx_.num());
    if (lx_.accept("LAYER"))
      while (lx_.peek() != ";") {
        g.layer = t_.findLayer(lx_.str());
        if (g.layer >= 0) db_.tracks.push_back(g);
      }
    lx_.skipStmt();
  }
  void via() {
    ViaDef v;
    v.name = lx_.str();
    v.fromDef = true;
    std::string rule;
    int lb = -1, lc = -1, lt = -1, rows = 1, cols = 1, cw = 0, ch = 0, sx = 0, sy = 0, ebx = 0, eby = 0, etx = 0, ety = 0, ox = 0, oy = 0;
    std::map<int, std::vector<Rect>> sh;
    while (!lx_.accept(";")) {
      lx_.expect("+");
      std::string k = lx_.str();
      if (k == "VIARULE") rule = lx_.str();
      else if (k == "CUTSIZE") { cw = c(lx_.num()); ch = c(lx_.num()); }
      else if (k == "LAYERS") { lb = layerRef(); lc = layerRef(); lt = layerRef(); }
      else if (k == "CUTSPACING") { sx = c(lx_.num()); sy = c(lx_.num()); }
      else if (k == "ENCLOSURE") { ebx = c(lx_.num()); eby = c(lx_.num()); etx = c(lx_.num()); ety = c(lx_.num()); }
      else if (k == "ROWCOL") { rows = (int)lx_.integer(); cols = (int)lx_.integer(); }
      else if (k == "ORIGIN") { ox = c(lx_.num()); oy = c(lx_.num()); }
      else if (k == "RECT") { int l = layerRef(); if (lx_.accept("+")) { lx_.str(); lx_.num(); } sh[l].push_back(rc()); }
      else while (lx_.peek() != "+" && lx_.peek() != ";") lx_.next();
    }
    if (!rule.empty() && lc >= 0) {
      v.rule = rule;
      v.bot = lb; v.cut = lc; v.top = lt;
      v.rows = rows; v.cols = cols; v.cutW = cw; v.cutH = ch; v.spX = sx; v.spY = sy;
      v.encBx = ebx; v.encBy = eby; v.encTx = etx; v.encTy = ety;
      int W = cols * cw + (cols - 1) * sx, H = rows * ch + (rows - 1) * sy;
      for (int r = 0; r < rows; r++)
        for (int q = 0; q < cols; q++) {
          int x = -W / 2 + q * (cw + sx) + ox, y = -H / 2 + r * (ch + sy) + oy;
          v.cutR.emplace_back(x, y, x + cw, y + ch);
        }
      v.finish();
      v.botR.push_back(v.cutBox.bloat(ebx, eby));
      v.topR.push_back(v.cutBox.bloat(etx, ety));
    } else {
      for (auto& p : sh) if (t_.layers[p.first].isCut()) { v.cut = p.first; v.cutR = p.second; }
      for (auto& p : sh) {
        if (t_.layers[p.first].isCut()) continue;
        if (p.first < v.cut) { v.bot = p.first; v.botR = p.second; } else { v.top = p.first; v.topR = p.second; }
      }
    }
    if (v.cut < 0 || v.bot < 0 || v.top < 0) { warn("DEF", 5, "via %s is incomplete and is ignored", v.name.c_str()); return; }
    v.finish();
    v.res = t_.layers[v.cut].cutRes / std::max<size_t>(1, v.cutR.size());
    auto it = t_.viaByName.find(v.name);
    if (it != t_.viaByName.end()) t_.vias[it->second] = v;
    else { t_.viaByName[v.name] = (int)t_.vias.size(); t_.vias.push_back(v); }
  }

  void component() {
    std::string n = unesc(lx_.str()), m = lx_.str();
    int mac = db_.findMacro(m);
    if (mac < 0) lx_.err("component " + n + " uses unknown macro " + m);
    int id = db_.findInst(n);
    Src src = Src::NETLIST;
    PStat st = PStat::NONE;
    Point p;
    Orient o = Orient::N;
    while (!lx_.accept(";")) {
      std::string k = lx_.str();
      if (k != "+") continue;
      k = lx_.str();
      if (k == "PLACED" || k == "FIXED" || k == "COVER") {
        st = k == "PLACED" ? PStat::PLACED : PStat::FIXED;
        p = pt();
        parseOrient(lx_.str(), o);
      } else if (k == "SOURCE") {
        std::string s = lx_.str();
        src = s == "DIST" ? Src::DIST : s == "TIMING" ? Src::TIMING : s == "USER" ? Src::USER : Src::NETLIST;
      }
    }
    if (id < 0) {
      if (!create_ && src == Src::NETLIST) { warn("DEF", 6, "component %s is not in the netlist", n.c_str()); return; }
      id = db_.addInst(n, mac);
    }
    Inst& i = db_.insts[id];
    i.src = src;
    if (st != PStat::NONE) { i.x = p.x; i.y = p.y; i.o = o; i.stat = st; }
    nComp++;
  }

  void pin() {
    std::string n = unesc(lx_.str()), netName = n;
    PinDir dir = PinDir::INOUT;
    Use use = Use::SIGNAL;
    std::vector<LShape> rel, all;
    bool placed = false, fixed = false;
    auto flush = [&](Point p, Orient o) {
      for (auto& s : rel) all.push_back({s.layer, rotRel(s.r, o).shift(p.x, p.y)});
      rel.clear();
    };
    while (!lx_.accept(";")) {
      std::string k = lx_.str();
      if (k != "+") continue;
      k = lx_.str();
      if (k == "NET") netName = unesc(lx_.str());
      else if (k == "DIRECTION") { std::string d = lx_.str(); dir = d == "INPUT" ? PinDir::INPUT : d == "OUTPUT" ? PinDir::OUTPUT : PinDir::INOUT; }
      else if (k == "USE") use = parseUse(lx_.str());
      else if (k == "LAYER") {
        int l = layerRef();
        while (lx_.peek() != "(") lx_.next();
        rel.push_back({l, rc()});
      } else if (k == "PLACED" || k == "FIXED" || k == "COVER") {
        Point p = pt();
        Orient o = Orient::N;
        parseOrient(lx_.str(), o);
        flush(p, o);
        placed = true;
        fixed = k != "PLACED";
      }
    }
    int id = db_.findPort(n);
    if (id < 0) {
      if (!create_ && !isPG(use)) { warn("DEF", 7, "pin %s is not in the netlist", n.c_str()); return; }
      id = db_.addPort(n, dir);
      int nt = db_.findNet(netName);
      if (nt < 0) nt = db_.addNet(netName, use);
      db_.connect(db_.ports[id].pin, nt);
    }
    Port& P = db_.ports[id];
    P.use = use;
    if (create_) P.dir = dir;
    if (placed && !all.empty()) {
      P.placed = true;
      P.fixed = fixed;
      P.layer = all[0].layer;
      P.box = all[0].r;
      P.extra.assign(all.begin() + 1, all.end());
    }
    nPin++;
  }

  void blockage() {
    std::string k = lx_.str();
    int layer = -1;
    PlaceBlockage pb;
    bool place = k == "PLACEMENT";
    if (k == "LAYER") layer = layerRef();
    std::vector<Rect> rs;
    while (!lx_.accept(";")) {
      std::string_view t = lx_.peek();
      if (t == "RECT") { lx_.next(); rs.push_back(rc()); }
      else if (t == "SOFT") { lx_.next(); pb.soft = true; }
      else if (t == "PARTIAL") { lx_.next(); pb.maxDensity = lx_.num() / 100; }
      else lx_.next();
    }
    for (auto& r : rs) {
      if (place) { pb.r = r; db_.pblocks.push_back(pb); }
      else if (layer >= 0) db_.rblocks.push_back({layer, r});
    }
  }

  void net(bool special) {
    std::string n = unesc(lx_.str());
    int id = db_.findNet(n);
    bool known = id >= 0;
    if (!known) {
      if (create_ || special) id = db_.addNet(n);
      else warn("DEF", 8, "net %s is not in the netlist", n.c_str());
    }
    if (id >= 0 && special) db_.nets[id].special = true;
    if (id >= 0 && !fp_) {  // the file replaces the routes that are there
      Net& N = db_.nets[id];
      if (special) { N.swires.clear(); N.svias.clear(); }
      else { N.wires.clear(); N.vias.clear(); N.patches.clear(); N.guides.clear(); N.routed = false; }
    }
    while (!lx_.accept(";")) {
      std::string k = lx_.str();
      if (k == "(") {
        std::string a = unesc(lx_.str()), b = lx_.str();
        while (!lx_.accept(")")) lx_.next();
        if (id < 0 || !create_) continue;
        if (a == "PIN") { int p = db_.findPort(unesc(b)); if (p >= 0) db_.connect(db_.ports[p].pin, id); continue; }
        if (a == "*") {
          for (auto& i : db_.insts) {
            int t = db_.mac(i).findTerm(b);
            if (t >= 0) db_.pins[i.pins[t]].net = id;
          }
          continue;
        }
        int i = db_.findInst(a);
        if (i < 0) { warn("DEF", 9, "net %s connects to unknown component %s", n.c_str(), a.c_str()); continue; }
        int t = db_.macOf(i).findTerm(b);
        if (t < 0) { warn("DEF", 10, "component %s has no pin %s", a.c_str(), b.c_str()); continue; }
        if (isPG(db_.macOf(i).terms[t].use)) db_.pins[db_.insts[i].pins[t]].net = id;
        else db_.connect(db_.insts[i].pins[t], id);
        continue;
      }
      if (k != "+") continue;
      k = lx_.str();
      if (k == "USE") { Use u = parseUse(lx_.str()); if (id >= 0) { db_.nets[id].use = u; if (isPG(u)) db_.nets[id].special = true; } }
      else if (k == "ROUTED" || k == "FIXED" || k == "COVER" || k == "NOSHIELD") {
        Net dummy;
        wiring(id >= 0 && !fp_ ? db_.nets[id] : dummy, special);
      }
    }
  }

  void wiring(Net& N, bool special) {
    for (;;) {
      int layer = layerRef();
      const Layer& L = t_.layers[layer];
      int width = L.width;
      SKind kind = SKind::OTHER;
      if (special) width = c(lx_.num());
      for (;;) {
        std::string_view t = lx_.peek();
        if (t == "+") {
          // Special wiring options.
          lx_.next();
          std::string o = lx_.str();
          if (o == "SHAPE") {
            std::string s = lx_.str();
            kind = s == "RING" ? SKind::RING : s == "STRIPE" ? SKind::STRIPE : s == "FOLLOWPIN" ? SKind::FOLLOWPIN : s == "PADRING" ? SKind::PADRING : SKind::OTHER;
          } else if (o == "STYLE") lx_.next();
        } else if (t == "TAPER") lx_.next();
        else if (t == "TAPERRULE" || t == "STYLE") { lx_.next(); lx_.next(); }
        else break;
      }
      Point cur;
      int curExt = -1;  // extension of the wire at cur, -1 = not given
      bool have = false;
      int curLayer = layer;
      for (;;) {
        std::string_view t = lx_.peek();
        if (t == "(") {
          lx_.next();
          Point q = cur;
          std::string a = lx_.str(), b = lx_.str();
          if (a != "*") q.x = c(atof(a.c_str()));
          if (b != "*") q.y = c(atof(b.c_str()));
          int ext = -1;
          if (lx_.peek() != ")") ext = c(lx_.num());
          lx_.expect(")");
          if (have && q != cur) {
            if (special) {
              int h = width / 2;
              Rect r(std::min(cur.x, q.x), std::min(cur.y, q.y), std::max(cur.x, q.x), std::max(cur.y, q.y));
              if (cur.y == q.y) { r.ly -= h; r.hy += width - h; } else { r.lx -= h; r.hx += width - h; }
              const int e0 = std::max(0, curExt), e1 = std::max(0, ext);
              if (cur.y == q.y) { r.lx -= cur.x < q.x ? e0 : e1; r.hx += cur.x < q.x ? e1 : e0; }
              else { r.ly -= cur.y < q.y ? e0 : e1; r.hy += cur.y < q.y ? e1 : e0; }
              N.swires.push_back({curLayer, r, kind});
            } else {
              Wire w;
              w.layer = curLayer; w.a = cur; w.b = q; w.width = width;
              N.wires.push_back(w);
              otherExt_ += (curExt >= 0 && curExt != width / 2) || (ext >= 0 && ext != width / 2);
            }
          }
          cur = q;
          curExt = ext;
          have = true;
        } else if (t == "NEW" || t == "+" || t == ";") break;
        else if (t == "MASK") { lx_.next(); lx_.next(); }
        else if (t == "VIRTUAL") { lx_.next(); have = false; }
        else if (t == "RECT") {
          lx_.next();
          lx_.expect("(");
          int a = c(lx_.num()), b = c(lx_.num()), d = c(lx_.num()), e = c(lx_.num());
          lx_.expect(")");
          N.patches.push_back({curLayer, Rect(cur.x + a, cur.y + b, cur.x + d, cur.y + e)});
        } else {
          std::string v = lx_.str();
          Orient o;
          auto it = t_.viaByName.find(v);
          if (it == t_.viaByName.end()) { if (parseOrient(v, o)) continue; lx_.err("unknown via " + v); }
          const ViaDef& V = t_.vias[it->second];
          int nx = 1, ny = 1, sx = 0, sy = 0;
          if (lx_.accept("DO")) {
            nx = (int)lx_.integer(); lx_.expect("BY"); ny = (int)lx_.integer();
            lx_.expect("STEP"); sx = c(lx_.num()); sy = c(lx_.num());
          }
          for (int i = 0; i < nx; i++)
            for (int j = 0; j < ny; j++) {
              Point p(cur.x + i * sx, cur.y + j * sy);
              if (special) N.svias.push_back({it->second, p, kind});
              else N.vias.push_back({it->second, p});
            }
          curLayer = V.bot == curLayer ? V.top : V.bot;
          curExt = -1;
        }
      }
      if (!special) N.routed = true;
      if (!lx_.accept("NEW")) return;
    }
  }
};

}  // namespace

void readDef(Db& db, const std::string& file, bool floorplanOnly) {
  Timer t;
  DefReader r(db, file, floorplanOnly);
  r.run();
  int nn = 0;
  for (auto& n : db.nets) nn += !n.dead;
  info("DEF", 1, "%s: %d components, %d pins, %d nets, %.2fs", file.substr(file.rfind('/') + 1).c_str(), r.nComp, r.nPin, nn, t.sec());
  if (r.otherExt_) warn("DEF", 11, "%d wires end with another extension than half of their width, which is what this tool assumes", r.otherExt_);
}

// A wire may run across a pin of its net and end somewhere else. Some readers look for pins only at the
// ends of wires and at vias, so such a wire is written in two pieces that meet on the pin.
static std::vector<Wire> cutAtPins(const Db& db, const Net& n) {
  std::vector<Wire> out = n.wires;
  std::vector<LShape> ps;
  for (int pin : n.pins) {
    ps.clear();
    db.pinShapes(pin, ps);
    int hit = -1;
    Rect at;
    bool reached = false;
    for (auto& q : ps) {
      for (size_t i = 0; i < out.size() && !reached; i++) {
        const Wire& w = out[i];
        if (w.layer != q.layer || !w.rect().overlaps(q.r)) continue;
        reached = q.r.contains(w.a) || q.r.contains(w.b);
        if (hit < 0) { hit = (int)i; at = q.r; }
      }
      for (size_t i = 0; i < n.vias.size() && hit >= 0 && !reached; i++) {
        const ViaDef& v = db.tech.vias[n.vias[i].via];
        reached = (v.bot == q.layer || v.top == q.layer) && q.r.contains(n.vias[i].p);
      }
      if (reached) break;
    }
    if (hit < 0 || reached) continue;
    Wire w = out[hit];
    Point c = at.center();
    const bool h = w.a.y == w.b.y;
    if (h) c.y = w.a.y; else c.x = w.a.x;
    const int lo = h ? std::min(w.a.x, w.b.x) : std::min(w.a.y, w.b.y), hi = h ? std::max(w.a.x, w.b.x) : std::max(w.a.y, w.b.y), k = h ? c.x : c.y;
    if (k <= lo || k >= hi) continue;
    out[hit].b = c;
    w.a = c;
    out.push_back(w);
  }
  return out;
}

void writeDef(const Db& db, const std::string& file) {
  FILE* f = fopen(file.c_str(), "w");
  if (!f) fail("DEF", 20, "cannot write %s", file.c_str());
  std::vector<char> big(1 << 20);
  setvbuf(f, big.data(), _IOFBF, big.size());
  const Tech& T = db.tech;
  auto ln = [&](int l) { return T.layers[l].name.c_str(); };
  fprintf(f, "VERSION 5.8 ;\nDIVIDERCHAR \"/\" ;\nBUSBITCHARS \"[]\" ;\nDESIGN %s ;\nUNITS DISTANCE MICRONS %d ;\n", db.design.c_str(), T.dbu);
  fprintf(f, "DIEAREA ( %d %d ) ( %d %d ) ;\n", db.die.lx, db.die.ly, db.die.hx, db.die.hy);
  for (auto& r : db.rows)
    fprintf(f, "ROW %s %s %d %d %s DO %d BY 1 STEP %d 0 ;\n", r.name.c_str(), T.sites[r.site].name.c_str(), r.x, r.y, orientName(r.o), r.n, r.step);
  for (auto& t : db.tracks)
    fprintf(f, "TRACKS %s %d DO %d STEP %d LAYER %s ;\n", t.vertical ? "X" : "Y", t.start, t.count, t.step, ln(t.layer));
  // Vias that are not in the LEF.
  int nv = 0;
  std::vector<char> used(T.vias.size(), 0);
  for (auto& n : db.nets) {
    if (n.dead) continue;
    for (auto& v : n.vias) used[v.via] = 1;
    for (auto& v : n.svias) used[v.via] = 1;
  }
  for (size_t i = 0; i < T.vias.size(); i++) nv += used[i] && T.vias[i].fromDef;
  if (nv) {
    fprintf(f, "VIAS %d ;\n", nv);
    for (size_t i = 0; i < T.vias.size(); i++) {
      const ViaDef& v = T.vias[i];
      if (!used[i] || !v.fromDef) continue;
      if (!v.rule.empty())
        fprintf(f, "    - %s + VIARULE %s + CUTSIZE %d %d + LAYERS %s %s %s + CUTSPACING %d %d + ENCLOSURE %d %d %d %d + ROWCOL %d %d ;\n",
                v.name.c_str(), v.rule.c_str(), v.cutW, v.cutH, ln(v.bot), ln(v.cut), ln(v.top), v.spX, v.spY, v.encBx, v.encBy, v.encTx, v.encTy, v.rows, v.cols);
      else {
        fprintf(f, "    - %s", v.name.c_str());
        for (auto& r : v.botR) fprintf(f, " + RECT %s ( %d %d ) ( %d %d )", ln(v.bot), r.lx, r.ly, r.hx, r.hy);
        for (auto& r : v.cutR) fprintf(f, " + RECT %s ( %d %d ) ( %d %d )", ln(v.cut), r.lx, r.ly, r.hx, r.hy);
        for (auto& r : v.topR) fprintf(f, " + RECT %s ( %d %d ) ( %d %d )", ln(v.top), r.lx, r.ly, r.hx, r.hy);
        fprintf(f, " ;\n");
      }
    }
    fprintf(f, "END VIAS\n");
  }
  fprintf(f, "COMPONENTS %d ;\n", db.liveInsts());
  for (auto& i : db.insts) {
    if (i.dead) continue;
    fprintf(f, "    - %s %s", i.name.c_str(), db.mac(i).name.c_str());
    if (i.src == Src::DIST) fprintf(f, " + SOURCE DIST");
    else if (i.src == Src::TIMING) fprintf(f, " + SOURCE TIMING");
    if (i.stat == PStat::PLACED) fprintf(f, " + PLACED ( %d %d ) %s", i.x, i.y, orientName(i.o));
    else if (i.stat == PStat::FIXED) fprintf(f, " + FIXED ( %d %d ) %s", i.x, i.y, orientName(i.o));
    fprintf(f, " ;\n");
  }
  fprintf(f, "END COMPONENTS\n");
  int np = 0;
  for (auto& p : db.ports) np += !p.dead;
  fprintf(f, "PINS %d ;\n", np);
  for (auto& p : db.ports) {
    if (p.dead) continue;
    int n = db.pins[p.pin].net;
    fprintf(f, "    - %s + NET %s", p.name.c_str(), n >= 0 ? db.nets[n].name.c_str() : p.name.c_str());
    if (isPG(p.use)) fprintf(f, " + SPECIAL");
    fprintf(f, " + DIRECTION %s + USE %s", p.dir == PinDir::INPUT ? "INPUT" : p.dir == PinDir::OUTPUT ? "OUTPUT" : "INOUT", useName(p.use));
    if (p.placed) {
      std::vector<LShape> s{{p.layer, p.box}};
      s.insert(s.end(), p.extra.begin(), p.extra.end());
      for (auto& q : s) {
        Point c = q.r.center();
        fprintf(f, "\n      + PORT\n        + LAYER %s ( %d %d ) ( %d %d )\n        + %s ( %d %d ) N", ln(q.layer), q.r.lx - c.x, q.r.ly - c.y, q.r.hx - c.x,
                q.r.hy - c.y, p.fixed || isPG(p.use) ? "FIXED" : "PLACED", c.x, c.y);
      }
    }
    fprintf(f, " ;\n");
  }
  fprintf(f, "END PINS\n");
  size_t nb = 0;
  for (auto& b : db.pblocks) nb += b.inst < 0;
  nb += db.rblocks.size();
  if (nb) {
    fprintf(f, "BLOCKAGES %zu ;\n", nb);
    for (auto& b : db.pblocks) {
      if (b.inst >= 0) continue;
      fprintf(f, "    - PLACEMENT");
      if (b.soft) fprintf(f, " + SOFT");
      if (b.maxDensity > 0) fprintf(f, " + PARTIAL %g", b.maxDensity * 100);
      fprintf(f, " RECT ( %d %d ) ( %d %d ) ;\n", b.r.lx, b.r.ly, b.r.hx, b.r.hy);
    }
    for (auto& b : db.rblocks)
      fprintf(f, "    - LAYER %s RECT ( %d %d ) ( %d %d ) ;\n", ln(b.layer), b.r.lx, b.r.ly, b.r.hx, b.r.hy);
    fprintf(f, "END BLOCKAGES\n");
  }
  int ns = 0;
  for (auto& n : db.nets) ns += !n.dead && isPG(n.use);
  if (ns) {
    fprintf(f, "SPECIALNETS %d ;\n", ns);
    for (size_t id = 0; id < db.nets.size(); id++) {
      const Net& n = db.nets[id];
      if (n.dead || !isPG(n.use)) continue;
      fprintf(f, "    - %s", n.name.c_str());
      // Terminals connected by name.
      std::map<std::string, int> tn;
      for (auto& i : db.insts) {
        if (i.dead) continue;
        const Macro& m = db.mac(i);
        for (size_t t = 0; t < m.terms.size(); t++)
          if (isPG(m.terms[t].use) && db.pins[i.pins[t]].net == (int)id) tn[m.terms[t].name]++;
      }
      for (int p : n.pins) if (db.pins[p].inst < 0) fprintf(f, " ( PIN %s )", db.ports[db.pins[p].term].name.c_str());
      for (auto& t : tn) fprintf(f, " ( * %s )", t.first.c_str());
      fprintf(f, " + USE %s", useName(n.use));
      static const char* sk[] = {"RING", "STRIPE", "FOLLOWPIN", "PADRING", "STRIPE"};
      bool first = true;
      for (auto& w : n.swires) {
        bool horiz = w.r.w() >= w.r.h();
        const char* pre = first ? "\n      + ROUTED" : "\n      NEW";
        first = false;
        if (horiz) fprintf(f, "%s %s %d + SHAPE %s ( %d %d ) ( %d * )", pre, ln(w.layer), w.r.h(), sk[(int)w.kind], w.r.lx, w.r.ly + w.r.h() / 2, w.r.hx);
        else fprintf(f, "%s %s %d + SHAPE %s ( %d %d ) ( * %d )", pre, ln(w.layer), w.r.w(), sk[(int)w.kind], w.r.lx + w.r.w() / 2, w.r.ly, w.r.hy);
      }
      for (auto& v : n.svias) {
        const char* pre = first ? "\n      + ROUTED" : "\n      NEW";
        first = false;
        fprintf(f, "%s %s 0 + SHAPE %s ( %d %d ) %s", pre, ln(T.vias[v.via].bot), sk[(int)v.kind], v.p.x, v.p.y, T.vias[v.via].name.c_str());
      }
      fprintf(f, " ;\n");
    }
    fprintf(f, "END SPECIALNETS\n");
  }
  int nn = 0;
  for (auto& n : db.nets) nn += !n.dead && !isPG(n.use);
  fprintf(f, "NETS %d ;\n", nn);
  for (auto& n : db.nets) {
    if (n.dead || isPG(n.use)) continue;
    fprintf(f, "    - %s", n.name.c_str());
    for (int p : n.pins) {
      const Pin& q = db.pins[p];
      if (q.inst < 0) fprintf(f, " ( PIN %s )", db.ports[q.term].name.c_str());
      else fprintf(f, " ( %s %s )", db.insts[q.inst].name.c_str(), db.macOf(q.inst).terms[q.term].name.c_str());
    }
    fprintf(f, " + USE %s", n.use == Use::CLOCK ? "CLOCK" : "SIGNAL");
    bool first = true;
    const std::vector<Wire> parts = cutAtPins(db, n);
    for (auto& w : parts) {
      const char* pre = first ? "\n      + ROUTED" : "\n      NEW";
      first = false;
      if (w.a.y == w.b.y) fprintf(f, "%s %s ( %d %d ) ( %d * )", pre, ln(w.layer), w.a.x, w.a.y, w.b.x);
      else fprintf(f, "%s %s ( %d %d ) ( * %d )", pre, ln(w.layer), w.a.x, w.a.y, w.b.y);
    }
    for (auto& v : n.vias) {
      const char* pre = first ? "\n      + ROUTED" : "\n      NEW";
      first = false;
      fprintf(f, "%s %s ( %d %d ) %s", pre, ln(T.vias[v.via].bot), v.p.x, v.p.y, T.vias[v.via].name.c_str());
    }
    for (auto& p : n.patches) {
      const char* pre = first ? "\n      + ROUTED" : "\n      NEW";
      first = false;
      Point c = p.r.center();
      fprintf(f, "%s %s ( %d %d ) RECT ( %d %d %d %d )", pre, ln(p.layer), c.x, c.y, p.r.lx - c.x, p.r.ly - c.y, p.r.hx - c.x, p.r.hy - c.y);
    }
    fprintf(f, " ;\n");
  }
  fprintf(f, "END NETS\nEND DESIGN\n");
  fclose(f);
  info("DEF", 3, "wrote %s", file.c_str());
}

void writeGuides(const Db& db, const std::string& file) {
  FILE* f = fopen(file.c_str(), "w");
  if (!f) fail("GRT", 20, "cannot write %s", file.c_str());
  for (auto& n : db.nets) {
    if (n.dead || n.guides.empty()) continue;
    fprintf(f, "%s\n(\n", n.name.c_str());
    for (auto& g : n.guides) fprintf(f, "%d %d %d %d %s\n", g.r.lx, g.r.ly, g.r.hx, g.r.hy, db.tech.layers[g.layer].name.c_str());
    fprintf(f, ")\n");
  }
  fclose(f);
  info("GRT", 21, "wrote %s", file.c_str());
}
void readGuides(Db& db, const std::string& file) {
  std::string s = readFile(file);
  int net = -1, cnt = 0;
  size_t i = 0;
  while (i < s.size()) {
    size_t j = s.find('\n', i);
    if (j == std::string::npos) j = s.size();
    std::string ln = s.substr(i, j - i);
    i = j + 1;
    std::vector<std::string> w = splitWs(ln);
    if (w.empty() || w[0] == "(" || w[0] == ")") continue;
    if (w.size() == 1) {
      net = db.findNet(w[0]);
      if (net < 0) warn("GRT", 22, "guide for unknown net %s", w[0].c_str());
      else { db.nets[net].guides.clear(); cnt++; }
    } else if (w.size() == 5 && net >= 0) {
      int l = db.tech.findLayer(w[4]);
      if (l < 0) fail("GRT", 23, "unknown layer %s in %s", w[4].c_str(), file.c_str());
      db.nets[net].guides.push_back({l, Rect(atoi(w[0].c_str()), atoi(w[1].c_str()), atoi(w[2].c_str()), atoi(w[3].c_str()))});
    }
  }
  info("GRT", 24, "read guides for %d nets", cnt);
}

}  // namespace hue

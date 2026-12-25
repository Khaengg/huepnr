// HuePnR - LEF 5.x reader (technology and macros).
#include <cmath>
#include <map>

#include "io/io.h"
#include "io/lexer.h"

namespace hue {
namespace {

class LefReader {
 public:
  LefReader(Db& db, const std::string& file) : db_(db), t_(db.tech), lx_(readFile(file), file, "LEF") {}

  void run() {
    while (!lx_.eof()) {
      std::string k = lx_.str();
      if (k == "UNITS") units();
      else if (k == "USEMINSPACING") { std::string what = lx_.str(), v = lx_.str(); if (what == "OBS") t_.obsMinSpacing = v != "OFF"; lx_.expect(";"); }
      else if (k == "MANUFACTURINGGRID") { t_.mfgGrid = d(lx_.num()); lx_.expect(";"); }
      else if (k == "LAYER") layer();
      else if (k == "VIA") via();
      else if (k == "VIARULE") viaRule();
      else if (k == "SITE") site();
      else if (k == "MACRO") macro();
      else if (k == "PROPERTYDEFINITIONS") { while (lx_.str() != "END") {} lx_.str(); }
      else if (k == "SPACING") { while (lx_.str() != "END") {} lx_.str(); }
      else if (k == "NONDEFAULTRULE") {
        std::string n = lx_.str();
        for (;;) {
          std::string a = lx_.str();
          if (a == "END" && std::string(lx_.peek()) == n) { lx_.next(); break; }
        }
      }
      else if (k == "BEGINEXT") { while (lx_.str() != "ENDEXT") {} }
      else if (k == "END") { if (lx_.accept("LIBRARY")) break; if (!lx_.eof()) lx_.next(); }
      else lx_.skipStmt();
    }
    finishLayers();
  }
  int nMacros = 0, nLayers = 0, nVias = 0;
  std::map<std::string, std::vector<std::string>> unchecked;  // rules without a check -> layers that have them

 private:
  void uncheckedRule(const Layer& L, const std::string& rule) {
    auto& v = unchecked[rule];
    if (v.empty() || v.back() != L.name) v.push_back(L.name);
  }
  int d(double um) {
    if (t_.dbu == 0) t_.dbu = 1000;
    double v = um * t_.dbu;
    return (int)std::lround(v);
  }
  int64_t d2(double um2) { if (t_.dbu == 0) t_.dbu = 1000; return (int64_t)std::llround(um2 * t_.dbu * t_.dbu); }

  void units() {
    for (;;) {
      std::string k = lx_.str();
      if (k == "END") { lx_.expect("UNITS"); return; }
      if (k == "DATABASE") {
        lx_.expect("MICRONS");
        int v = (int)lx_.integer();
        if (t_.dbu == 0) t_.dbu = v;
        else if (t_.dbu != v)
          warn("LEF", 2, "database units %d differ from the units already loaded (%d); values are rescaled", v, t_.dbu);
        lx_.expect(";");
      } else lx_.skipStmt();
    }
  }

  void layer() {
    std::string name = lx_.str();
    int id;
    auto it = t_.layerByName.find(name);
    if (it != t_.layerByName.end()) id = it->second;
    else {
      id = (int)t_.layers.size();
      t_.layers.emplace_back();
      t_.layers[id].name = name;
      t_.layers[id].idx = id;
      t_.layerByName[name] = id;
      nLayers++;
    }
    Layer L = t_.layers[id];
    for (;;) {
      std::string k = lx_.str();
      if (k == "END") { if (lx_.str() != name) lx_.err("LAYER " + name + " is not closed"); break; }
      if (k == "TYPE") {
        std::string v = lx_.str();
        if (v == "ROUTING") L.type = LayerType::ROUTING;
        else if (v == "CUT") L.type = LayerType::CUT;
        else if (v == "MASTERSLICE") L.type = LayerType::MASTERSLICE;
        else if (v == "OVERLAP") L.type = LayerType::OVERLAP;
        lx_.skipStmt();
      } else if (k == "DIRECTION") {
        L.horizontal = lx_.str() != "VERTICAL";
        lx_.skipStmt();
      } else if (k == "PITCH") {
        L.pitchX = L.pitchY = d(lx_.num());
        if (lx_.isNum()) L.pitchY = d(lx_.num());
        lx_.skipStmt();
      } else if (k == "OFFSET") {
        L.offX = L.offY = d(lx_.num());
        if (lx_.isNum()) L.offY = d(lx_.num());
        lx_.skipStmt();
      } else if (k == "WIDTH") { L.width = d(lx_.num()); lx_.skipStmt(); }
      else if (k == "MINWIDTH") { L.minWidth = d(lx_.num()); lx_.skipStmt(); }
      else if (k == "MAXWIDTH") { L.maxWidth = d(lx_.num()); lx_.skipStmt(); }
      else if (k == "AREA") { L.minArea = d2(lx_.num()); lx_.skipStmt(); }
      else if (k == "MINENCLOSEDAREA") { L.minEnclosedArea = d2(lx_.num()); lx_.skipStmt(); }
      else if (k == "MINSTEP" || k == "MINIMUMCUT" || k == "MINSIZE" || k == "PROTRUSIONWIDTH" || k == "ARRAYSPACING") { uncheckedRule(L, k); lx_.skipStmt(); }
      else if (k == "THICKNESS") { L.thickness = lx_.num(); lx_.skipStmt(); }
      else if (k == "HEIGHT") { L.height = lx_.num(); lx_.skipStmt(); }
      else if (k == "RESISTANCE") {
        if (lx_.accept("RPERSQ")) L.rPerSq = lx_.num();
        else if (lx_.isNum()) L.cutRes = lx_.num();
        lx_.skipStmt();
      } else if (k == "CAPACITANCE") {
        if (lx_.accept("CPERSQDIST")) L.cArea = lx_.num();
        lx_.skipStmt();
      } else if (k == "EDGECAPACITANCE") { L.cEdge = lx_.num(); lx_.skipStmt(); }
      else if (k == "SPACING") spacing(L);
      else if (k == "SPACINGTABLE") spacingTable(L);
      else if (k == "ENCLOSURE") {
        EnclosureRule e;
        if (lx_.accept("BELOW")) e.above = false;
        else if (lx_.accept("ABOVE")) e.below = false;
        if (lx_.isNum()) {
          e.ov1 = d(lx_.num());
          e.ov2 = d(lx_.num());
          if (lx_.accept("WIDTH")) e.minWidth = d(lx_.num());
          L.encl.push_back(e);
        }
        lx_.skipStmt();
      } else if (k == "ANTENNAAREARATIO" || k == "ANTENNASIDEAREARATIO") {
        L.antRatio = lx_.num();
        L.antSide = k == "ANTENNASIDEAREARATIO";
        lx_.skipStmt();
      } else if (k == "ANTENNADIFFSIDEAREARATIO" || k == "ANTENNADIFFAREARATIO") {
        L.antSide = k == "ANTENNADIFFSIDEAREARATIO";
        if (lx_.accept("PWL")) {
          L.antDiffPwl.clear();
          lx_.expect("(");
          while (lx_.accept("(")) {
            double a = lx_.num(), b = lx_.num();
            lx_.expect(")");
            L.antDiffPwl.emplace_back(a, b);
          }
          lx_.expect(")");
        } else if (lx_.isNum()) L.antDiffPwl = {{0.0, lx_.num()}};
        lx_.skipStmt();
      } else if (k == "PROPERTY") property(L);
      else if (k == "DCCURRENTDENSITY") { if (lx_.accept("AVERAGE") && lx_.isNum()) L.dcDensity = lx_.num(); lx_.skipStmt(); }
      else if (k == "ACCURRENTDENSITY") lx_.skipStmt();
      else lx_.skipStmt();
    }
    t_.layers[id] = L;
  }

  void spacing(Layer& L) {
    int s = d(lx_.num());
    if (L.type == LayerType::CUT) {
      bool other = false;
      while (!lx_.accept(";")) {
        std::string k = lx_.str();
        if (k == "ADJACENTCUTS" || k == "PARALLELOVERLAP" || k == "AREA") { uncheckedRule(L, k + " spacing"); other = true; }
        else if (k == "SAMENET" || k == "LAYER") other = true;
      }
      if (!other) L.spacing = std::max(L.spacing, s);
      return;
    }
    if (lx_.accept("RANGE")) {
      RangeRule r;
      r.spacing = s;
      r.lo = d(lx_.num());
      r.hi = d(lx_.num());
      L.ranges.push_back(r);
      lx_.skipStmt();
    } else if (lx_.accept("ENDOFLINE")) {
      uncheckedRule(L, "ENDOFLINE spacing");
      lx_.skipStmt();
    } else if (lx_.peek() == ";") {
      L.spacing = L.spacing == 0 ? s : std::min(L.spacing, s);
      lx_.next();
    } else lx_.skipStmt();  // SAMENET, LENGTHTHRESHOLD, NOTCHLENGTH, ...
  }

  void spacingTable(Layer& L) {
    if (!lx_.accept("PARALLELRUNLENGTH")) { uncheckedRule(L, "SPACINGTABLE " + lx_.str()); lx_.skipStmt(); return; }
    L.tblPrl.clear(); L.tblWidth.clear(); L.tblSp.clear();
    while (lx_.isNum()) L.tblPrl.push_back(d(lx_.num()));
    while (lx_.accept("WIDTH")) {
      L.tblWidth.push_back(d(lx_.num()));
      std::vector<int> row;
      while (lx_.isNum()) row.push_back(d(lx_.num()));
      L.tblSp.push_back(row);
    }
    lx_.skipStmt();
    if (!L.tblSp.empty() && !L.tblSp[0].empty() && L.spacing == 0) L.spacing = L.tblSp[0][0];
  }

  void property(Layer& L) {
    // Only the LEF58 pieces that the flow understands.
    while (!lx_.accept(";")) {
      std::string n = lx_.str();
      std::string v = lx_.str();
      if (n == "LEF58_TYPE" && v.find("TYPE") != std::string::npos && L.type == LayerType::ROUTING &&
          v.find("MIMCAP") != std::string::npos)
        L.type = LayerType::OTHER;
      else if (n.rfind("LEF58_", 0) == 0 && n != "LEF58_TYPE") uncheckedRule(L, n);
      if (lx_.eof()) break;
    }
  }

  Rect rect() {
    if (lx_.accept("MASK")) lx_.num();
    double a = lx_.num(), b = lx_.num(), c = lx_.num(), e = lx_.num();
    return Rect(d(std::min(a, c)), d(std::min(b, e)), d(std::max(a, c)), d(std::max(b, e)));
  }

  int layerRef() {
    std::string n = lx_.str();
    int id = t_.findLayer(n);
    if (id < 0) lx_.err("unknown layer " + n);
    return id;
  }

  void via() {
    std::string name = lx_.str();
    ViaDef v;
    v.name = name;
    while (!lx_.accept(";")) {
      std::string_view t = lx_.peek();
      if (t == "DEFAULT") { v.isDefault = true; lx_.next(); }
      else if (t == "TOPOFSTACKONLY" || t == "GENERATED") lx_.next();
      else break;
    }
    std::vector<std::pair<int, std::vector<Rect>>> ls;
    for (;;) {
      std::string k = lx_.str();
      if (k == "END") { lx_.str(); break; }
      if (k == "LAYER") {
        int l = layerRef();
        lx_.skipStmt();
        ls.emplace_back(l, std::vector<Rect>());
      } else if (k == "RECT") {
        if (ls.empty()) lx_.err("RECT before LAYER in VIA " + name);
        ls.back().second.push_back(rect());
        lx_.skipStmt();
      } else if (k == "RESISTANCE") { v.res = lx_.num(); lx_.skipStmt(); }
      else lx_.skipStmt();
    }
    std::vector<int> metals;
    for (auto& p : ls) {
      if (t_.layers[p.first].isCut()) { v.cut = p.first; v.cutR = p.second; }
      else metals.push_back(p.first);
    }
    for (auto& p : ls) {
      if (t_.layers[p.first].isCut()) continue;
      if (v.cut >= 0 && p.first < v.cut) { v.bot = p.first; v.botR = p.second; }
      else { v.top = p.first; v.topR = p.second; }
    }
    if (v.cut < 0 || v.bot < 0 || v.top < 0) return;  // e.g. poly contacts without metal
    v.finish();
    if (!t_.viaByName.count(name)) {
      t_.viaByName[name] = (int)t_.vias.size();
      t_.vias.push_back(v);
      nVias++;
    }
  }

  void viaRule() {
    ViaRuleGen r;
    r.name = lx_.str();
    bool gen = false;
    while (true) {
      if (lx_.accept("GENERATE")) gen = true;
      else if (lx_.accept("DEFAULT")) r.isDefault = true;
      else break;
    }
    struct Part { int layer; int ex = 0, ey = 0; bool hasEnc = false; Rect cut; int sx = 0, sy = 0; bool hasCut = false; };
    std::vector<Part> ps;
    for (;;) {
      std::string k = lx_.str();
      if (k == "END") { lx_.str(); break; }
      if (k == "LAYER") { Part p; p.layer = layerRef(); ps.push_back(p); lx_.skipStmt(); }
      else if (k == "ENCLOSURE" && !ps.empty()) {
        ps.back().ex = d(lx_.num());
        ps.back().ey = d(lx_.num());
        ps.back().hasEnc = true;
        lx_.skipStmt();
      } else if (k == "RECT" && !ps.empty()) { ps.back().cut = rect(); ps.back().hasCut = true; lx_.skipStmt(); }
      else if (k == "SPACING" && !ps.empty()) {
        ps.back().sx = d(lx_.num());
        lx_.expect("BY");
        ps.back().sy = d(lx_.num());
        lx_.skipStmt();
      } else lx_.skipStmt();
    }
    if (!gen) return;
    for (auto& p : ps)
      if (p.hasCut) { r.cut = p.layer; r.cutR = p.cut; r.spX = p.sx; r.spY = p.sy; }
    for (auto& p : ps) {
      if (p.hasCut) continue;
      if (p.layer < r.cut) { r.bot = p.layer; r.encBx = p.ex; r.encBy = p.ey; }
      else { r.top = p.layer; r.encTx = p.ex; r.encTy = p.ey; }
    }
    if (r.cut >= 0 && r.bot >= 0 && r.top >= 0) t_.viaRules.push_back(r);
  }

  void site() {
    Site s;
    s.name = lx_.str();
    for (;;) {
      std::string k = lx_.str();
      if (k == "END") { lx_.str(); break; }
      if (k == "CLASS") { s.cls = lx_.str(); lx_.skipStmt(); }
      else if (k == "SIZE") {
        s.w = d(lx_.num());
        lx_.expect("BY");
        s.h = d(lx_.num());
        lx_.skipStmt();
      } else if (k == "SYMMETRY") {
        while (!lx_.accept(";")) {
          std::string v = lx_.str();
          if (v == "X") s.symX = true;
          else if (v == "Y") s.symY = true;
          else if (v == "R90") s.symR90 = true;
        }
      } else lx_.skipStmt();
    }
    if (!t_.siteByName.count(s.name)) {
      t_.siteByName[s.name] = (int)t_.sites.size();
      t_.sites.push_back(s);
    }
  }

  void geometries(std::vector<LShape>& out, const char* endWord) {
    int layer = -1;
    int width = 0;
    for (;;) {
      std::string_view pk = lx_.peek();
      if (pk == "END" || pk == endWord) return;
      std::string k = lx_.str();
      if (k == "LAYER") {
        std::string n = lx_.str();
        layer = t_.findLayer(n);
        width = layer >= 0 ? t_.layers[layer].width : 0;
        lx_.skipStmt();
      } else if (k == "WIDTH") { width = d(lx_.num()); lx_.skipStmt(); }
      else if (k == "RECT") {
        bool iter = lx_.accept("ITERATE");
        Rect r = rect();
        if (iter) {
          lx_.expect("DO"); int nx = (int)lx_.integer();
          lx_.expect("BY"); int ny = (int)lx_.integer();
          lx_.expect("STEP"); int sx = d(lx_.num()), sy = d(lx_.num());
          for (int i = 0; i < nx; i++)
            for (int j = 0; j < ny; j++)
              if (layer >= 0) out.push_back({layer, r.shift(i * sx, j * sy)});
        } else if (layer >= 0) out.push_back({layer, r});
        lx_.skipStmt();
      } else if (k == "POLYGON") {
        if (lx_.accept("MASK")) lx_.num();
        std::vector<Point> pts;
        while (lx_.isNum()) { int x = d(lx_.num()); int y = d(lx_.num()); pts.emplace_back(x, y); }
        if (layer >= 0)
          for (auto& r : polygonToRects(pts)) out.push_back({layer, r});
        lx_.skipStmt();
      } else if (k == "PATH") {
        if (lx_.accept("MASK")) lx_.num();
        std::vector<Point> pts;
        while (lx_.isNum()) { int x = d(lx_.num()); int y = d(lx_.num()); pts.emplace_back(x, y); }
        int h = width / 2;
        for (size_t i = 0; i + 1 < pts.size(); i++) {
          Rect r(std::min(pts[i].x, pts[i + 1].x) - h, std::min(pts[i].y, pts[i + 1].y) - h,
                 std::max(pts[i].x, pts[i + 1].x) + h, std::max(pts[i].y, pts[i + 1].y) + h);
          if (layer >= 0) out.push_back({layer, r});
        }
        lx_.skipStmt();
      } else if (k == "VIA") {
        if (lx_.accept("ITERATE")) { lx_.skipStmt(); continue; }
        int x = d(lx_.num()), y = d(lx_.num());
        std::string vn = lx_.str();
        auto it = t_.viaByName.find(vn);
        if (it != t_.viaByName.end()) {
          const ViaDef& v = t_.vias[it->second];
          for (auto& r : v.botR) out.push_back({v.bot, r.shift(x, y)});
          for (auto& r : v.cutR) out.push_back({v.cut, r.shift(x, y)});
          for (auto& r : v.topR) out.push_back({v.top, r.shift(x, y)});
        }
        lx_.skipStmt();
      } else lx_.skipStmt();
    }
  }

  void macro() {
    Macro m;
    m.name = lx_.str();
    int ox = 0, oy = 0;
    for (;;) {
      std::string k = lx_.str();
      if (k == "END") { if (lx_.str() != m.name) lx_.err("MACRO " + m.name + " is not closed"); break; }
      if (k == "CLASS") {
        m.cls = lx_.str();
        if (lx_.peek() != ";") m.sub = lx_.str();
        lx_.skipStmt();
      } else if (k == "ORIGIN") { ox = d(lx_.num()); oy = d(lx_.num()); m.origin = Point(ox, oy); lx_.skipStmt(); }
      else if (k == "SIZE") {
        m.w = d(lx_.num());
        lx_.expect("BY");
        m.h = d(lx_.num());
        lx_.skipStmt();
      } else if (k == "SYMMETRY") {
        while (!lx_.accept(";")) {
          std::string v = lx_.str();
          if (v == "X") m.symX = true;
          else if (v == "Y") m.symY = true;
          else if (v == "R90") m.symR90 = true;
        }
      } else if (k == "SITE") {
        std::string s = lx_.str();
        auto it = t_.siteByName.find(s);
        if (it != t_.siteByName.end() && m.site < 0) m.site = it->second;
        lx_.skipStmt();
      } else if (k == "PIN") pin(m);
      else if (k == "OBS") { geometries(m.obs, "END"); lx_.expect("END"); }
      else if (k == "DENSITY") { while (lx_.str() != "END") {} }
      else lx_.skipStmt();
    }
    if (ox || oy) {
      for (auto& t : m.terms) for (auto& s : t.shapes) s.r = s.r.shift(ox, oy);
      for (auto& s : m.obs) s.r = s.r.shift(ox, oy);
    }
    for (size_t i = 0; i < m.terms.size(); i++) m.termIdx[m.terms[i].name] = (int)i;
    openPins(m);
    nMacros++;
    db_.addMacro(std::move(m));
  }

  // An obstruction that touches a signal pin would make every wire to that pin a violation.
  void openPins(Macro& m) {
    for (auto& o : m.obs) {
      std::vector<Rect> left = {o.r};
      const Layer& L = t_.layers[o.layer];
      if (L.isRouting()) for (auto& t : m.terms) {
        if (isPG(t.use)) continue;
        for (auto& s : t.shapes) {
          if (s.layer != o.layer || !s.r.touches(o.r)) continue;
          const Rect p = s.r.bloat(L.spacingFor(L.width, 0));
          std::vector<Rect> next;
          for (auto& r : left) {
            const Rect c = r.intersect(p);
            if (c.w() <= 0 || c.h() <= 0) { next.push_back(r); continue; }
            for (const Rect& q : {Rect(r.lx, r.ly, r.hx, c.ly), Rect(r.lx, c.hy, r.hx, r.hy), Rect(r.lx, c.ly, c.lx, c.hy), Rect(c.hx, c.ly, r.hx, c.hy)}) if (q.w() > 0 && q.h() > 0) next.push_back(q);
          }
          left.swap(next);
        }
      }
      for (auto& r : left) m.obsOpen.push_back({o.layer, r});
    }
  }

  void pin(Macro& m) {
    MTerm t;
    t.name = lx_.str();
    for (;;) {
      std::string k = lx_.str();
      if (k == "END") { lx_.str(); break; }
      if (k == "DIRECTION") {
        std::string v = lx_.str();
        if (v == "INPUT") t.dir = PinDir::INPUT;
        else if (v == "OUTPUT") t.dir = PinDir::OUTPUT;
        else if (v == "INOUT") t.dir = PinDir::INOUT;
        else t.dir = PinDir::FEEDTHRU;
        lx_.skipStmt();
      } else if (k == "USE") { t.use = parseUse(lx_.str()); lx_.skipStmt(); }
      else if (k == "ANTENNAGATEAREA") { t.antGate = std::max(t.antGate, lx_.num()); lx_.skipStmt(); }
      else if (k == "ANTENNADIFFAREA") { t.antDiff = std::max(t.antDiff, lx_.num()); lx_.skipStmt(); }
      else if (k == "PORT") {
        while (lx_.peek() == "CLASS") lx_.skipStmt();
        geometries(t.shapes, "END");
        lx_.expect("END");
      } else lx_.skipStmt();
    }
    m.terms.push_back(std::move(t));
  }

  void finishLayers() {
    t_.routing.assign(1, -1);
    t_.cuts.assign(1, -1);
    for (auto& L : t_.layers) {
      if (L.type == LayerType::ROUTING) {
        L.level = (int)t_.routing.size();
        t_.routing.push_back(L.idx);
        t_.cuts.push_back(-1);
        if (L.minWidth == 0) L.minWidth = L.width;
        if (L.spacing == 0) L.spacing = L.width;
      } else if (L.type == LayerType::CUT) {
        L.level = (int)t_.routing.size() - 1;
        if (L.level >= 1) t_.cuts[L.level] = L.idx;
      }
    }
    for (auto& v : t_.vias)
      if (v.res == 0 && v.cut >= 0 && !v.cutR.empty()) v.res = t_.layers[v.cut].cutRes / v.cutR.size();
  }

  Db& db_;
  Tech& t_;
  Lexer lx_;
};

}  // namespace

void readLef(Db& db, const std::string& file) {
  LefReader r(db, file);
  r.run();
  info("LEF", 1, "%s: %d layers, %d vias, %d macros", file.substr(file.rfind('/') + 1).c_str(), r.nLayers, r.nVias, r.nMacros);
  for (auto& u : r.unchecked) {
    std::string s;
    for (auto& l : u.second) s += " " + l;
    warn("LEF", 3, "the router does not check %s, defined for%s", u.first.c_str(), s.c_str());
  }
}

}  // namespace hue

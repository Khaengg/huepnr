// Power distribution network: global connections, followpins, stripes, rings and via stacks.
#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

#include "fp/fp.h"
#include "util/log.h"

namespace hue {

int powerNet(Db& db, const std::string& name, Use use) {
  int n = db.findNet(name);
  if (n < 0) n = db.addNet(name, use);
  db.nets[n].use = use;
  db.nets[n].special = true;
  return n;
}

void globalConnect(Db& db, const Pdn& p) {
  if (p.gc.empty()) { warn("PDN", 1, "no global connections are defined"); return; }
  int n = 0;
  std::map<std::string, std::vector<char>> pinOk;  // per macro: rule -> terminal match cache
  std::vector<std::vector<int>> byMacro(db.macros.size());
  std::vector<char> known(db.macros.size(), 0);
  bool allInst = true;
  for (auto& g : p.gc) allInst &= g.instStr == ".*" || g.instStr == "*";
  for (size_t i = 0; i < db.insts.size(); i++) {
    Inst& I = db.insts[i];
    if (I.dead) continue;
    const Macro& m = db.mac(I);
    if (allInst) {
      auto& v = byMacro[I.macro];
      if (!known[I.macro]) {
        known[I.macro] = 1;
        v.assign(m.terms.size(), -1);
        for (size_t t = 0; t < m.terms.size(); t++) for (auto& g : p.gc) if (v[t] < 0 && std::regex_search(m.terms[t].name, g.pin)) v[t] = g.net;
      }
      for (size_t t = 0; t < v.size(); t++) if (v[t] >= 0 && db.pins[I.pins[t]].net != v[t]) { db.pins[I.pins[t]].net = v[t]; n++; }
    } else
      for (size_t t = 0; t < m.terms.size(); t++)
        for (auto& g : p.gc)
          if (std::regex_search(m.terms[t].name, g.pin) && std::regex_search(I.name, g.inst)) { if (db.pins[I.pins[t]].net != g.net) { db.pins[I.pins[t]].net = g.net; n++; } break; }
  }
  info("PDN", 2, "connected %d power and ground pins", n);
}

Pdn& pdn() { static Pdn p; return p; }

void connectNewCells(Db& db, const Pdn& p) {
  std::map<std::string, int> net;  // terminal name -> supply net
  std::vector<int> open;
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead) continue;
    const Macro& m = db.mac(I);
    for (size_t t = 0; t < m.terms.size(); t++) {
      if (!isPG(m.terms[t].use)) continue;
      int n = db.pins[I.pins[t]].net;
      if (n < 0) open.push_back(I.pins[t]);
      else net.emplace(m.terms[t].name, n);
    }
  }
  for (int q : open) {
    const Inst& I = db.insts[db.pins[q].inst];
    const std::string& t = db.mac(I).terms[db.pins[q].term].name;
    int n = -1;
    for (auto& g : p.gc) if (std::regex_search(t, g.pin) && std::regex_search(I.name, g.inst)) { n = g.net; break; }
    if (n < 0) { auto it = net.find(t); if (it != net.end()) n = it->second; }
    if (n >= 0) db.pins[q].net = n;
  }
}

namespace {

int snap(int v, int g) { return g <= 1 ? v : (int)std::lround((double)v / g) * g; }

struct Arr {  // cut array choice for one cut layer
  const ViaRuleGen* rule = nullptr;
  int rows = 0, cols = 0;
  int cw = 0, ch = 0, px = 0, py = 0;
  int ebx = 0, eby = 0, etx = 0, ety = 0;
  int w() const { return cw + (cols - 1) * px; }
  int h() const { return ch + (rows - 1) * py; }
};

class Gen {
 public:
  Gen(Db& d) : db(d), T(d.tech) {}
  Db& db;
  Tech& T;

  // Array between routing levels l and l+1 centred on box. A limit rectangle bounds the pad on that side.
  bool choose(int l, const Rect& box, bool limB, bool limT, const Rect& lowR, const Rect& highR, Arr& best) {
    int cut = l < (int)T.cuts.size() ? T.cuts[l] : -1;
    if (cut < 0) return false;
    int64_t bestScore = -1;
    Point c = box.center();
    auto consider = [&](Arr a) {
      const Layer& CL = T.layers[cut];
      if (a.px < a.cw + CL.spacing) a.px = a.cw + CL.spacing;
      if (a.py < a.ch + CL.spacing) a.py = a.ch + CL.spacing;
      int bw = box.w(), bh = box.h();
      a.cols = bw >= a.cw ? (bw - a.cw) / a.px + 1 : 1;
      a.rows = bh >= a.ch ? (bh - a.ch) / a.py + 1 : 1;
      auto fits = [&](const Rect& R, int ex, int ey) { return Rect(c.x - a.w() / 2 - ex, c.y - a.h() / 2 - ey, c.x - a.w() / 2 + a.w() + ex, c.y - a.h() / 2 + a.h() + ey); (void)R; };
      auto ok = [&](const Rect& R, int ex, int ey) { return R.contains(fits(R, ex, ey)); };
      while (a.cols > 1 && ((limB && !ok(lowR, a.ebx, a.eby)) || (limT && !ok(highR, a.etx, a.ety)))) {
        // Shrink in the direction that does not fit.
        Rect pb = fits(lowR, a.ebx, a.eby), pt = fits(highR, a.etx, a.ety);
        bool x = (limB && (pb.lx < lowR.lx || pb.hx > lowR.hx)) || (limT && (pt.lx < highR.lx || pt.hx > highR.hx));
        if (x) a.cols--; else break;
      }
      while (a.rows > 1 && ((limB && !ok(lowR, a.ebx, a.eby)) || (limT && !ok(highR, a.etx, a.ety)))) a.rows--;
      bool good = (!limB || ok(lowR, a.ebx, a.eby)) && (!limT || ok(highR, a.etx, a.ety));
      int over = (int)std::max({0, a.w() + 2 * std::max(a.ebx, a.etx) - bw, a.h() + 2 * std::max(a.eby, a.ety) - bh});
      int64_t score = (good ? (int64_t)1 << 50 : 0) + ((int64_t)a.rows * a.cols << 24) - over - (a.ebx + a.eby + a.etx + a.ety);
      if (score > bestScore) { bestScore = score; best = a; }
    };
    for (auto& r : T.viaRules) {
      if (r.cut != cut) continue;
      Arr a;
      a.rule = &r;
      a.cw = r.cutR.w(); a.ch = r.cutR.h(); a.px = r.spX; a.py = r.spY;
      a.ebx = r.encBx; a.eby = r.encBy; a.etx = r.encTx; a.ety = r.encTy;
      consider(a);
    }
    if (bestScore < 0) {
      // No generate rule: derive one from the default via.
      for (auto& v : T.vias) {
        if (v.cut != cut || v.cutR.empty() || v.fromDef) continue;
        Arr a;
        a.cw = v.cutR[0].w(); a.ch = v.cutR[0].h();
        a.px = a.cw + T.layers[cut].spacing; a.py = a.ch + T.layers[cut].spacing;
        a.ebx = (v.botBox.w() - v.cutBox.w()) / 2; a.eby = (v.botBox.h() - v.cutBox.h()) / 2;
        a.etx = (v.topBox.w() - v.cutBox.w()) / 2; a.ety = (v.topBox.h() - v.cutBox.h()) / 2;
        consider(a);
      }
    }
    return bestScore >= 0;
  }

  int makeVia(int l, const Arr& a) {
    int cut = T.cuts[l];
    std::string nm = strf("pv%d_%d_%dx%d_%d_%d_%d_%d_%d_%d", l, l + 1, a.cols, a.rows, a.px, a.py, a.ebx, a.eby, a.etx, a.ety);
    auto it = T.viaByName.find(nm);
    if (it != T.viaByName.end()) return it->second;
    ViaDef v;
    v.name = nm;
    v.bot = T.routing[l]; v.top = T.routing[l + 1]; v.cut = cut;
    v.fromDef = true;
    v.rule = a.rule ? a.rule->name : "";
    v.rows = a.rows; v.cols = a.cols;
    v.cutW = a.cw; v.cutH = a.ch; v.spX = a.px - a.cw; v.spY = a.py - a.ch;
    v.encBx = a.ebx; v.encBy = a.eby; v.encTx = a.etx; v.encTy = a.ety;
    int x0 = -a.w() / 2, y0 = -a.h() / 2;
    for (int r = 0; r < a.rows; r++) for (int c = 0; c < a.cols; c++) v.cutR.push_back(Rect(x0 + c * a.px, y0 + r * a.py, x0 + c * a.px + a.cw, y0 + r * a.py + a.ch));
    v.botR.push_back(Rect(x0 - a.ebx, y0 - a.eby, x0 + a.w() + a.ebx, y0 + a.h() + a.eby));
    v.topR.push_back(Rect(x0 - a.etx, y0 - a.ety, x0 + a.w() + a.etx, y0 + a.h() + a.ety));
    v.finish();
    int id = (int)T.vias.size();
    T.viaByName[nm] = id;
    T.vias.push_back(v);
    return id;
  }

  // Stack from level lo to hi inside the overlap of two shapes.
  bool stack(Net& net, int lo, int hi, const Rect& low, const Rect& high) {
    Rect box = low.intersect(high);
    if (box.w() <= 0 || box.h() <= 0) return false;
    int g = std::max(1, T.mfgGrid);
    Point c(snap(box.center().x, g), snap(box.center().y, g));
    std::vector<Arr> a(hi - lo);
    for (int l = lo; l < hi; l++) if (!choose(l, box, l == lo, l + 1 == hi, low, high, a[l - lo])) return false;
    // Both pads on an intermediate layer share one rectangle.
    for (int l = lo + 1; l < hi; l++) {
      Arr &d = a[l - 1 - lo], &u = a[l - lo];
      const Layer& L = T.rl(l);
      int w = std::max({d.w() + 2 * d.etx, u.w() + 2 * u.ebx, L.width}), h = std::max({d.h() + 2 * d.ety, u.h() + 2 * u.eby, L.width});
      auto even = [&](int v) { return ((v + 2 * g - 1) / (2 * g)) * 2 * g; };
      w = even(w); h = even(h);
      if (L.minArea > 0 && (int64_t)w * h < L.minArea) {
        // Grow along the preferred direction.
        if (L.horizontal) w = even((int)((L.minArea + h - 1) / h)); else h = even((int)((L.minArea + w - 1) / w));
      }
      d.etx = (w - d.w()) / 2; d.ety = (h - d.h()) / 2;
      u.ebx = (w - u.w()) / 2; u.eby = (h - u.h()) / 2;
    }
    for (int l = lo; l < hi; l++) net.svias.push_back({makeVia(l, a[l - lo]), c, SKind::STRIPE});
    return true;
  }
};

struct Shape { int level; Rect r; SKind kind; };

// Subtract blockers from a strip along its direction.
std::vector<Rect> cutStrip(const Rect& r, bool horizontal, const std::vector<Rect>& bl) {
  std::vector<Rect> cur = {r};
  for (auto& b : bl) {
    std::vector<Rect> nx;
    for (auto& s : cur) {
      if (!s.overlaps(b)) { nx.push_back(s); continue; }
      if (horizontal) {
        if (b.lx > s.lx) nx.push_back(Rect(s.lx, s.ly, b.lx, s.hy));
        if (b.hx < s.hx) nx.push_back(Rect(b.hx, s.ly, s.hx, s.hy));
      } else {
        if (b.ly > s.ly) nx.push_back(Rect(s.lx, s.ly, s.hx, b.ly));
        if (b.hy < s.hy) nx.push_back(Rect(s.lx, b.hy, s.hx, s.hy));
      }
    }
    cur = nx;
  }
  return cur;
}

}  // namespace

int fitVia(Db& db, int lowLevel, const Rect& low, const Rect& high, Point& at) {
  Gen g(db);
  Rect box = low.intersect(high);
  if (box.w() <= 0 || box.h() <= 0) return -1;
  Arr a;
  if (!g.choose(lowLevel, box, true, true, low, high, a)) return -1;
  at = Point(snap(box.center().x, std::max(1, db.tech.mfgGrid)), snap(box.center().y, std::max(1, db.tech.mfgGrid)));
  return g.makeVia(lowLevel, a);
}

namespace { int removeFloating(Db& db, int net, const std::vector<std::pair<int, Rect>>& pins); }

void generatePdn(Db& db, const Pdn& P) {
  if (P.power < 0 || P.ground < 0) fail("PDN", 10, "set_voltage_domain has to name the power and ground nets");
  if (db.rows.empty()) fail("PDN", 11, "create the floorplan before the power grid");
  if (P.grids.empty()) fail("PDN", 12, "no grid is defined");
  Tech& T = db.tech;
  Gen gen(db);
  int nets[2] = {P.ground, P.power};
  for (int n : nets) { db.nets[n].swires.clear(); db.nets[n].svias.clear(); }
  int g = std::max(1, T.mfgGrid);

  // Which rail is at the bottom of an unflipped cell?
  int railW = 0;
  bool groundAtBottom = true;
  for (auto& m : db.macros) {
    if (m.cls != "CORE" || m.fromLiberty) continue;
    bool any = false;
    for (auto& t : m.terms) {
      if (!isPG(t.use)) continue;
      for (auto& s : t.shapes)
        if (s.layer == T.routing[1] || (T.numRouting() > 1 && s.layer == T.routing[2]))
          if (s.r.w() >= m.w && s.r.ly <= 0 && s.r.hy >= 0) { groundAtBottom = t.use == Use::GROUND; railW = std::max(railW, s.r.h()); any = true; }
    }
    if (any) break;
  }

  std::vector<Shape> sh[2];
  std::vector<std::pair<int, Rect>> macroObs;  // blocked areas per level
  struct MacroPin { int net; int level; Rect r; };
  std::vector<MacroPin> macroPins;
  int halo = 0;
  for (auto& gr : P.grids) if (gr.macro) halo = std::max(halo, *std::max_element(gr.halo, gr.halo + 4));
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat == PStat::NONE || db.mac(I).isCore()) continue;
    const Macro& m = db.mac(I);
    for (auto& o : m.obs) if (T.layers[o.layer].isRouting()) macroObs.emplace_back(T.layers[o.layer].level, db.termRect(I, o.r));
    for (size_t t = 0; t < m.terms.size(); t++) for (auto& s : m.terms[t].shapes) {
      if (!T.layers[s.layer].isRouting()) continue;
      Rect r = db.termRect(I, s.r);
      int pn = db.pins[I.pins[t]].net;
      if (pn == P.power || pn == P.ground) macroPins.push_back({pn == P.power, T.layers[s.layer].level, r});
      else macroObs.emplace_back(T.layers[s.layer].level, r);
    }
  }
  auto blockers = [&](int level, int width) {
    std::vector<Rect> v;
    const Layer& L = T.rl(level);
    int sp = L.spacingFor(width, 1 << 28);
    for (auto& o : macroObs) if (o.first == level) v.push_back(o.second.bloat(sp));
    for (auto& mp : macroPins) if (mp.level == level) v.push_back(mp.r.bloat(sp));
    for (auto& b : db.rblocks) if (b.layer == T.routing[level]) v.push_back(b.r.bloat(sp));
    return v;
  };
  auto push = [&](int which, int level, const Rect& r, SKind k, bool horiz) {
    for (auto& q : cutStrip(r, horiz, blockers(level, r.minDim()))) {
      if (q.maxDim() < 2 * q.minDim() && q.maxDim() < T.rl(level).pitch() * 2) continue;
      sh[which].push_back({level, q, k});
    }
  };

  // Rings.
  Rect ringIn = db.core, ringOut = db.core;
  for (auto& gr : P.grids)
    for (auto& R : gr.rings) {
      const Layer &LH = T.layers[R.layerH], &LV = T.layers[R.layerV];
      int first = R.startPower ? 1 : 0;
      for (int k = 0; k < 2; k++) {
        int w = first ^ k;
        int ox = k * (R.widthV + R.spaceV), oy = k * (R.widthH + R.spaceH);
        Rect in(db.core.lx - R.off[0] - ox, db.core.ly - R.off[1] - oy, db.core.hx + R.off[2] + ox, db.core.hy + R.off[3] + oy);
        Rect out(in.lx - R.widthV, in.ly - R.widthH, in.hx + R.widthV, in.hy + R.widthH);
        if (!db.die.contains(out)) fail("PDN", 13, "the ring does not fit between the core and the die edge (needs %.3f um)", db.toUm(db.core.lx - out.lx));
        push(w, LH.level, Rect(out.lx, out.ly, out.hx, in.ly), SKind::RING, true);
        push(w, LH.level, Rect(out.lx, in.hy, out.hx, out.hy), SKind::RING, true);
        push(w, LV.level, Rect(out.lx, out.ly, in.lx, out.hy), SKind::RING, false);
        push(w, LV.level, Rect(in.hx, out.ly, out.hx, out.hy), SKind::RING, false);
        ringOut.merge(out);
      }
    }
  (void)ringIn;

  for (auto& gr : P.grids) {
    if (gr.macro) continue;
    for (auto& s : gr.stripes) {
      const Layer& L = T.layers[s.layer];
      if (s.followpins) {
        int w = s.width > 0 ? s.width : railW;
        if (w <= 0) fail("PDN", 14, "give -width for the followpins on %s", L.name.c_str());
        std::map<std::pair<int, int>, std::vector<std::pair<int, int>>> rails;  // (y, net) -> x intervals
        for (auto& r : db.rows) {
          int h = T.sites[r.site].h;
          bool flipped = r.o == Orient::FS || r.o == Orient::S;
          int bottom = groundAtBottom != flipped ? 0 : 1;
          rails[{r.y, bottom}].emplace_back(r.x, r.x + r.n * r.step);
          rails[{r.y + h, 1 - bottom}].emplace_back(r.x, r.x + r.n * r.step);
        }
        for (auto& e : rails) {
          auto& v = e.second;
          std::sort(v.begin(), v.end());
          int lo = v[0].first, hi = v[0].second;
          auto flush = [&] {
            int a = lo, b = hi;
            if (s.extendToRing) { if (a == db.core.lx) a = ringOut.lx; if (b == db.core.hx) b = ringOut.hx; }
            push(e.first.second, L.level, Rect(a, e.first.first - w / 2, b, e.first.first - w / 2 + w), SKind::FOLLOWPIN, true);
          };
          for (size_t k = 1; k < v.size(); k++) { if (v[k].first <= hi) hi = std::max(hi, v[k].second); else { flush(); lo = v[k].first; hi = v[k].second; } }
          flush();
        }
        continue;
      }
      if (s.width <= 0 || s.pitch <= 0) fail("PDN", 15, "stripes on %s need -width and -pitch", L.name.c_str());
      int sp = s.spacing >= 0 ? s.spacing : s.pitch / 2 - s.width;
      if (sp < L.spacingFor(s.width, 1 << 28)) fail("PDN", 16, "the stripes on %s are closer than the spacing rule allows", L.name.c_str());
      bool horiz = L.horizontal;
      Rect area = db.core;
      Rect ext = db.core;
      // Reach the outer edge of the rails at the core boundary.
      if (!horiz) { ext.ly -= railW / 2; ext.hy += railW / 2; }
      if (s.extendToBoundary) ext = db.die;
      else if (s.extendToRing) ext = ringOut;
      int lo = horiz ? area.ly : area.lx, hi = horiz ? area.hy : area.hx;
      const TrackGrid* tg = s.snapToTrack ? db.prefTracks(s.layer) : nullptr;
      int k = 0;
      for (int64_t p = lo + s.offset; p <= hi; p += s.pitch, k++) {
        if (s.count > 0 && k >= s.count) break;
        for (int j = 0; j < 2; j++) {
          int which = (s.startPower ? 1 : 0) ^ j;
          int c = (int)p + j * (s.width + sp);
          if (tg) c = tg->start + (int)std::lround((double)(c - tg->start) / tg->step) * tg->step;
          int a = snap(c - s.width / 2, g);
          if (a < lo - s.width / 2 || a + s.width > hi + s.width / 2) continue;
          if (a + s.width > (horiz ? db.die.hy : db.die.hx)) continue;
          push(which, L.level, horiz ? Rect(ext.lx, a, ext.hx, a + s.width) : Rect(a, ext.ly, a + s.width, ext.hy), SKind::STRIPE, horiz);
        }
      }
    }
  }

  // Rails between macros can miss every strap. Such a channel gets straps of its own, long enough to
  // meet the layer above.
  int channels = 0, narrow = 0;
  for (auto& gr : P.grids) {
    if (gr.macro) continue;
    for (auto& s : gr.stripes) {
      const Layer& L = T.layers[s.layer];
      if (s.followpins || L.horizontal) continue;
      int rail = -1, above = -1;
      for (auto& c : gr.connects) {
        const int b = T.layers[c.bot].level, t = T.layers[c.top].level;
        if (t == L.level && std::any_of(gr.stripes.begin(), gr.stripes.end(), [&](const PdnStripe& q) { return q.followpins && T.layers[q.layer].level == b; })) rail = b;
        if (b == L.level) above = t;
      }
      if (rail < 0) continue;
      std::map<std::pair<int, int>, std::vector<Rect>> lone[2];  // x interval -> rails from bottom to top
      for (int w = 0; w < 2; w++) {
        for (auto& r : sh[w]) if (r.level == rail && r.kind == SKind::FOLLOWPIN && std::none_of(sh[w].begin(), sh[w].end(), [&](const Shape& q) { return q.level == L.level && q.r.lx >= r.r.lx && q.r.hx <= r.r.hx && q.r.ly <= r.r.ly && q.r.hy >= r.r.hy; })) lone[w][{r.r.lx, r.r.hx}].push_back(r.r);
        for (auto& e : lone[w]) std::sort(e.second.begin(), e.second.end(), [](const Rect& a, const Rect& b) { return a.ly < b.ly; });
      }
      const int row = db.rowHeight(), sp = L.spacingFor(s.width, 1 << 28);
      for (int w = 0; w < 2; w++) for (auto& e : lone[w]) {
        const int x0 = e.first.first, x1 = e.first.second;
        const bool both = lone[1 - w].count(e.first) > 0;
        auto& v = e.second;
        for (size_t i = 0, j; i < v.size(); i = j) {
          for (j = i + 1; j < v.size() && v[j].ly - v[j - 1].hy <= 3 * row; j++) {}
          int lo = v[i].ly, hi = v[j - 1].hy, best = -1, up = INT32_MAX;
          // The closest strap above this channel, when none crosses it.
          for (auto& q : sh[w]) if (q.level == above && q.r.lx <= x0 && q.r.hx >= x1) {
            int d = std::max({0, lo - q.r.ly, q.r.hy - hi});
            if (d < up) { up = d; best = q.r.ly; }
          }
          if (best >= 0) { lo = std::min(lo, best); for (auto& q : sh[w]) if (q.level == above && q.r.ly == best) hi = std::max(hi, q.r.hy); }
          // A place that keeps clear of the other shapes on the layer.
          std::vector<Rect> busy = blockers(L.level, s.width);
          for (int k = 0; k < 2; k++) for (auto& q : sh[k]) if (q.level == L.level) busy.push_back(q.r.bloat(sp));
          const int want = both ? x0 + (int)((int64_t)(x1 - x0) * (w == 0 ? 1 : 2) / 3) : (x0 + x1) / 2;
          int at = -1;
          for (int d = 0; d <= x1 - x0 && at < 0; d += std::max(g, s.width / 4)) for (int k : {-1, 1}) {
            Rect r(snap(want + k * d - s.width / 2, g), lo, 0, hi);
            r.hx = r.lx + s.width;
            if (r.lx < x0 || r.hx > x1 || std::any_of(busy.begin(), busy.end(), [&](const Rect& b) { return b.overlaps(r); })) continue;
            at = r.lx;
            break;
          }
          if (at < 0) { narrow++; continue; }
          push(w, L.level, Rect(at, lo, at + s.width, hi), SKind::STRIPE, false);
          channels++;
        }
      }
    }
  }
  if (channels) info("PDN", 23, "added %d straps in channels between macros", channels);
  if (narrow) warn("PDN", 24, "%d channels have no room for a strap", narrow);

  // Vias. Shapes are sorted to find overlaps quickly.
  int nv = 0, bad = 0;
  std::set<std::pair<int, int>> conn;
  for (auto& gr : P.grids) for (auto& c : gr.connects) conn.insert({T.layers[c.bot].level, T.layers[c.top].level});
  for (int w = 0; w < 2; w++) {
    Net& N = db.nets[nets[w]];
    std::vector<Shape> all = sh[w];
    for (auto& mp : macroPins) if (mp.net == w) all.push_back({mp.level, mp.r, SKind::OTHER});
    for (auto& c : conn) {
      int lo = std::min(c.first, c.second), hi = std::max(c.first, c.second);
      std::vector<const Shape*> A, B;
      for (auto& s : all) { if (s.level == lo) A.push_back(&s); if (s.level == hi) B.push_back(&s); }
      std::sort(B.begin(), B.end(), [](const Shape* a, const Shape* b) { return a->r.lx < b->r.lx; });
      for (auto a : A)
        for (auto b : B) {
          if (b->r.lx >= a->r.hx) break;
          if (!a->r.overlaps(b->r)) continue;
          if (a->kind == SKind::OTHER && b->kind == SKind::OTHER) continue;
          if (gen.stack(N, lo, hi, a->r, b->r)) nv++; else bad++;
        }
    }
    for (auto& s : sh[w]) N.swires.push_back({T.routing[s.level], s.r, s.kind});
  }
  if (bad) warn("PDN", 17, "%d crossings could not hold a via", bad);
  int floating = 0;
  for (int w = 0; w < 2; w++) {
    std::vector<std::pair<int, Rect>> pins;
    for (auto& mp : macroPins) if (mp.net == w) pins.emplace_back(T.routing[mp.level], mp.r);
    floating += removeFloating(db, nets[w], pins);
  }
  if (floating) info("PDN", 25, "removed %d pieces of straps without a connection", floating);

  // Block pins on the requested layers, or on the topmost one.
  std::set<int> pl;
  int topL = 0;
  for (auto& gr : P.grids) for (int l : gr.pinLayers) pl.insert(l);
  for (int w = 0; w < 2; w++) for (auto& s : db.nets[nets[w]].swires) topL = std::max(topL, T.layers[s.layer].level);
  if (pl.empty() && topL) pl.insert(T.routing[topL]);
  for (int w = 0; w < 2; w++) {
    Net& N = db.nets[nets[w]];
    int pi = db.findPort(N.name);
    if (pi < 0) { pi = db.addPort(N.name, PinDir::INOUT); }
    Port& Q = db.ports[pi];
    Q.use = N.use;
    db.pins[Q.pin].net = nets[w];
    Q.extra.clear();
    Q.placed = Q.fixed = false;
    for (auto& s : N.swires) {
      if (!pl.count(s.layer)) continue;
      if (!Q.placed) { Q.layer = s.layer; Q.box = s.r; Q.placed = Q.fixed = true; }
      else Q.extra.push_back({s.layer, s.r});
    }
  }
  std::map<std::string, int> cnt;
  for (int w = 0; w < 2; w++) for (auto& s : db.nets[nets[w]].swires) cnt[T.layers[s.layer].name + (s.kind == SKind::FOLLOWPIN ? " followpins" : s.kind == SKind::RING ? " ring segments" : " stripes")]++;
  std::string txt;
  for (auto& c : cnt) txt += (txt.empty() ? "" : ", ") + std::to_string(c.second) + " " + c.first;
  info("PDN", 18, "%s, %d via stacks", txt.c_str(), nv);
  db.routeRev++;
  checkPowerGrid(db, true);
}

namespace {

// Metal of the power nets with the pieces that touch each other.
struct Metal {
  struct S { int layer; Rect r; int net, id, wire; bool rail; };  // wire: index into Net::swires or -1
  std::vector<S> v;
  std::vector<int> par;
  int shorts = 0;
  int find(int x) { while (par[x] != x) x = par[x] = par[par[x]]; return x; }

  Metal(const Db& db, const std::vector<int>& nets) {
    const Tech& T = db.tech;
    for (int n : nets) {
      const Net& N = db.nets[n];
      for (size_t i = 0; i < N.swires.size(); i++) v.push_back({N.swires[i].layer, N.swires[i].r, n, (int)v.size(), (int)i, N.swires[i].kind == SKind::FOLLOWPIN});
      for (auto& a : N.svias) {
        const ViaDef& d = T.vias[a.via];
        int id = (int)v.size();
        for (auto& r : d.botR) v.push_back({d.bot, r.shift(a.p.x, a.p.y), n, id, -1, false});
        for (auto& r : d.topR) v.push_back({d.top, r.shift(a.p.x, a.p.y), n, id, -1, false});
      }
    }
    par.resize(v.size());
    std::iota(par.begin(), par.end(), 0);
    for (size_t i = 0; i < v.size(); i++) par[find((int)i)] = find(v[i].id);
    std::vector<int> ord(v.size());
    std::iota(ord.begin(), ord.end(), 0);
    std::sort(ord.begin(), ord.end(), [&](int a, int b) { return v[a].layer != v[b].layer ? v[a].layer < v[b].layer : v[a].r.lx < v[b].r.lx; });
    std::vector<int> act;
    for (size_t k = 0; k < ord.size(); k++) {
      const S& a = v[ord[k]];
      size_t w = 0;
      for (int j : act) {
        const S& b = v[j];
        if (b.layer != a.layer || b.r.hx < a.r.lx) continue;
        act[w++] = j;
        if (!a.r.touches(b.r)) continue;
        if (a.net == b.net) par[find(ord[k])] = find(j); else shorts++;
      }
      act.resize(w);
      act.push_back(ord[k]);
    }
  }
};

// Straps that reach neither a rail nor a macro, such as the ends cut off by a macro.
int removeFloating(Db& db, int net, const std::vector<std::pair<int, Rect>>& pins) {
  Metal m(db, {net});
  std::set<int> keep;
  for (size_t i = 0; i < m.v.size(); i++) {
    bool on = m.v[i].rail;
    for (auto& p : pins) on |= p.first == m.v[i].layer && p.second.touches(m.v[i].r);
    if (on) keep.insert(m.find((int)i));
  }
  Net& N = db.nets[net];
  std::vector<char> drop(N.swires.size(), 0);
  int c = 0;
  for (size_t i = 0; i < m.v.size(); i++) if (m.v[i].wire >= 0 && !keep.count(m.find((int)i))) { drop[m.v[i].wire] = 1; c++; }
  size_t w = 0;
  for (size_t i = 0; i < N.swires.size(); i++) if (!drop[i]) N.swires[w++] = N.swires[i];
  N.swires.resize(w);
  return c;
}

}  // namespace

int checkPowerGrid(Db& db, bool verbose) {
  std::vector<int> nets;
  for (size_t n = 0; n < db.nets.size(); n++) if (!db.nets[n].dead && isPG(db.nets[n].use)) nets.push_back((int)n);
  Metal m(db, nets);
  auto& v = m.v;
  const int shorts = m.shorts, nn = (int)nets.size();
  auto find = [&](int x) { return m.find(x); };
  if (v.empty()) { if (verbose) warn("PDN", 20, "there is no power grid"); return 1; }
  int opens = 0;
  std::map<int, std::map<int, double>> comp;
  for (size_t i = 0; i < v.size(); i++) comp[v[i].net][find((int)i)] += (double)v[i].r.w() * v[i].r.h();
  std::map<int, int> mainC;
  for (auto& c : comp) { double b = -1; for (auto& q : c.second) if (q.second > b) { b = q.second; mainC[c.first] = q.first; } }
  int railOpen = 0;
  for (size_t i = 0; i < v.size(); i++) if (v[i].rail && find((int)i) != mainC[v[i].net]) railOpen++;
  for (auto& c : comp) opens += (int)c.second.size() - 1;
  if (verbose) {
    if (shorts || opens) warn("PDN", 21, "power grid check: %d shorts, %d separate pieces, %d rails not connected", shorts, opens, railOpen);
    else info("PDN", 22, "power grid check: %d nets, all shapes connected, no shorts", nn);
  }
  return shorts + opens;
}

}  // namespace hue

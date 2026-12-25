#include <algorithm>
#include <cmath>
#include <set>

#include "fp/fp.h"
#include "util/log.h"

namespace hue {

static int snapUp(int v, int g) { return g <= 1 ? v : (v >= 0 ? (v + g - 1) / g : -((-v) / g)) * g; }
static int snapDown(int v, int g) { return g <= 1 ? v : (v >= 0 ? v / g : -((-v + g - 1) / g)) * g; }

void initFloorplan(Db& db, const FloorplanOptions& o) {
  int si = -1;
  if (!o.site.empty()) {
    auto it = db.tech.siteByName.find(o.site);
    if (it == db.tech.siteByName.end()) fail("FP", 1, "no site named %s in the LEF files", o.site.c_str());
    si = it->second;
  } else {
    for (size_t i = 0; i < db.tech.sites.size(); i++) if (db.tech.sites[i].cls == "CORE") { si = (int)i; break; }
    if (si < 0) fail("FP", 2, "the LEF files define no core site");
  }
  const Site& S = db.tech.sites[si];
  if (S.w <= 0 || S.h <= 0) fail("FP", 3, "site %s has no size", S.name.c_str());
  Rect die, core;
  double cells = 0;
  for (auto& i : db.insts) if (!i.dead) cells += (double)db.mac(i).w * db.mac(i).h;
  int grid = std::max(1, db.tech.mfgGrid);
  if (o.byArea) {
    die = o.die;
    core = o.core;
    if (!die.contains(core)) fail("FP", 4, "the core area is outside the die area");
  } else {
    if (o.utilization <= 0 || o.utilization > 1) fail("FP", 5, "utilization must be between 0 and 100%%");
    double a = cells / o.utilization, w = std::sqrt(a / o.aspect), h = w * o.aspect;
    core = Rect(o.space[2], o.space[0], o.space[2] + (int)std::ceil(w), o.space[0] + (int)std::ceil(h));
    core.lx = snapUp(core.lx, S.w);
    core.ly = snapUp(core.ly, S.h);
    core.hx = core.lx + std::max(S.w, (int)std::ceil(w / S.w) * S.w);
    core.hy = core.ly + std::max(S.h, (int)std::ceil(h / S.h) * S.h);
    die = Rect(0, 0, snapUp(core.hx + o.space[3], grid), snapUp(core.hy + o.space[1], grid));
  }
  db.die = die;
  // Rows start on the site grid so that cell pins line up with the routing tracks.
  Rect c(snapUp(core.lx - die.lx, S.w) + die.lx, snapUp(core.ly - die.ly, S.h) + die.ly, core.hx, core.hy);
  int nr = (c.hy - c.ly) / S.h, ns = (c.hx - c.lx) / S.w;
  if (nr <= 0 || ns <= 0) fail("FP", 6, "the core area is too small for one row");
  db.rows.clear();
  for (int r = 0; r < nr; r++) {
    Row w;
    w.name = strf("ROW_%d", r);
    w.site = si;
    w.x = c.lx;
    w.y = c.ly + r * S.h;
    w.o = r % 2 ? Orient::FS : Orient::N;
    w.n = ns;
    w.step = S.w;
    db.rows.push_back(w);
  }
  db.core = Rect(c.lx, c.ly, c.lx + ns * S.w, c.ly + nr * S.h);
  double ca = (double)db.core.w() * db.core.h();
  info("FP", 7, "die %.3f x %.3f um, core %.3f x %.3f um, %d rows of %d sites (%s), utilization %.1f%%", db.toUm(die.w()), db.toUm(die.h()), db.toUm(db.core.w()), db.toUm(db.core.h()), nr, ns,
       S.name.c_str(), 100 * cells / ca);
  if (cells > ca) warn("FP", 8, "the cells do not fit into the core");
  metric("die_area_um2", db.toUm2((double)die.w() * die.h()));
  metric("core_area_um2", db.toUm2(ca));
}

void makeTracks(Db& db, int layer, int xOff, int xPitch, int yOff, int yPitch) {
  const Layer& L = db.tech.layers[layer];
  if (!L.isRouting()) fail("FP", 10, "%s is not a routing layer", L.name.c_str());
  if (db.die.w() <= 0) fail("FP", 11, "create the floorplan before the tracks");
  if (xPitch <= 0) xPitch = L.pitchX;
  if (yPitch <= 0) yPitch = L.pitchY;
  if (xOff < 0) xOff = L.offX;
  if (yOff < 0) yOff = L.offY;
  if (xPitch <= 0 || yPitch <= 0) fail("FP", 12, "layer %s has no pitch", L.name.c_str());
  db.tracks.erase(std::remove_if(db.tracks.begin(), db.tracks.end(), [&](const TrackGrid& t) { return t.layer == layer; }), db.tracks.end());
  auto add = [&](bool vert, int off, int pitch, int size, int base) {
    // Keep the first and last wire inside the die.
    TrackGrid t;
    t.layer = layer;
    t.vertical = vert;
    t.step = pitch;
    int hw = L.width / 2;
    while (off < hw) off += pitch;
    if (size - off < hw) return;
    t.start = base + off;
    t.count = (size - off - hw) / pitch + 1;
    db.tracks.push_back(t);
  };
  add(true, xOff, xPitch, db.die.w(), db.die.lx);
  add(false, yOff, yPitch, db.die.h(), db.die.ly);
}

void makeAllTracks(Db& db) {
  for (int l = 1; l <= db.tech.numRouting(); l++) makeTracks(db, db.tech.routing[l], -1, -1, -1, -1);
}

void placeMacro(Db& db, int inst, Point at, Orient o) {
  Inst& I = db.insts[inst];
  I.x = at.x;
  I.y = at.y;
  I.o = o;
  I.stat = PStat::FIXED;
  const Macro& m = db.mac(I);
  for (bool vertical : {true, false}) {
    // Distance from the pins to the next track, per layer; the layer with the most pins decides.
    std::map<int, std::map<int, int>> votes;
    std::map<int, int> pins;
    for (auto& t : m.terms) {
      if (isPG(t.use)) continue;
      for (auto& s : t.shapes) {
        const Layer& L = db.tech.layers[s.layer];
        if (!L.isRouting() || L.horizontal == vertical) continue;
        const TrackGrid* g = db.prefTracks(s.layer);
        if (!g || g->step <= 0) continue;
        Point c = db.termRect(I, s.r).center();
        int d = (g->start - (vertical ? c.x : c.y)) % g->step;
        if (d < 0) d += g->step;
        if (2 * d > g->step) d -= g->step;
        votes[s.layer][d]++;
        pins[s.layer]++;
      }
    }
    int layer = -1, best = 0, move = 0;
    for (auto& p : pins) if (layer < 0 || p.second > pins[layer]) layer = p.first;
    if (layer < 0) continue;
    for (auto& v : votes[layer]) if (v.second > best) { best = v.second; move = v.first; }
    const int grid = std::max(1, db.tech.mfgGrid);
    move = move / grid * grid;
    (vertical ? I.x : I.y) += move;
  }
  Rect b = db.instBox(inst);
  if (!db.core.contains(b)) warn("FP", 40, "macro %s reaches out of the core", I.name.c_str());
  for (size_t i = 0; i < db.insts.size(); i++) {
    if ((int)i == inst || db.insts[i].dead || db.insts[i].stat == PStat::NONE || db.mac(db.insts[i]).isCore()) continue;
    Rect c = db.instBox((int)i);
    if (std::max(b.lx, c.lx) < std::min(b.hx, c.hx) && std::max(b.ly, c.ly) < std::min(b.hy, c.hy)) warn("FP", 41, "macros %s and %s overlap", I.name.c_str(), db.insts[i].name.c_str());
  }
  db.placeRev++;
}

void cutRows(Db& db, int hx, int hy) {
  std::vector<Rect> bl;
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat == PStat::NONE || db.mac(I).isCore()) continue;
    bl.push_back(db.instBox((int)i).bloat(hx, hy));
  }
  for (auto& b : db.pblocks) if (!b.soft && b.maxDensity <= 0) bl.push_back(b.r);
  if (bl.empty()) return;
  std::vector<Row> out;
  int cut = 0;
  for (auto& r : db.rows) {
    int h = db.tech.sites[r.site].h;
    std::vector<std::pair<int, int>> iv = {{r.x, r.x + r.n * r.step}};
    for (auto& b : bl) {
      if (b.ly >= r.y + h || b.hy <= r.y) continue;
      std::vector<std::pair<int, int>> nv;
      for (auto& s : iv) {
        if (b.hx <= s.first || b.lx >= s.second) { nv.push_back(s); continue; }
        int a = snapDown(b.lx - r.x, r.step) + r.x, c = snapUp(b.hx - r.x, r.step) + r.x;
        if (a > s.first) nv.emplace_back(s.first, a);
        if (c < s.second) nv.emplace_back(c, s.second);
      }
      iv = nv;
    }
    if (iv.size() != 1 || iv[0].second - iv[0].first != r.n * r.step) cut++;
    int k = 0;
    for (auto& s : iv) {
      Row w = r;
      w.x = s.first;
      w.n = (s.second - s.first) / r.step;
      if (w.n <= 0) continue;
      if (iv.size() > 1) w.name = r.name + strf("_%d", ++k);
      out.push_back(w);
    }
  }
  db.rows = out;
  info("FP", 13, "%d rows cut around macros and blockages, %d row segments", cut, (int)out.size());
}

void placeTapcells(Db& db, const TapOptions& o) {
  if (db.rows.empty()) fail("FP", 20, "create the floorplan before placing tap cells");
  // Forget cells of an earlier run.
  for (size_t i = 0; i < db.insts.size(); i++) {
    const std::string& n = db.insts[i].name;
    if (!db.insts[i].dead && db.insts[i].src == Src::DIST && (n.compare(0, 8, "TAPCELL_") == 0 || n.compare(0, 7, "ENDCAP_") == 0)) db.deleteInst((int)i);
  }
  cutRows(db, o.haloX, o.haloY);
  std::vector<int> ord(db.rows.size());
  for (size_t i = 0; i < ord.size(); i++) ord[i] = (int)i;
  std::sort(ord.begin(), ord.end(), [&](int a, int b) { return db.rows[a].y != db.rows[b].y ? db.rows[a].y < db.rows[b].y : db.rows[a].x < db.rows[b].x; });
  std::set<int> ys;
  for (auto& r : db.rows) ys.insert(r.y);
  std::vector<int> yv(ys.begin(), ys.end());
  int ne = 0, nt = 0;
  auto put = [&](const char* pre, int m, const Row& r, int x) {
    int id = db.addInst(strf("%s%d", pre, m == o.tapMaster && pre[0] == 'T' ? ++nt : ++ne), m);
    Inst& I = db.insts[id];
    I.x = x;
    I.y = r.y;
    I.o = r.o;
    I.stat = PStat::FIXED;
    I.src = Src::DIST;
  };
  for (int k : ord) {
    const Row& r = db.rows[k];
    int ri = (int)(std::lower_bound(yv.begin(), yv.end(), r.y) - yv.begin());
    int lo = r.x, hi = r.x + r.n * r.step;
    if (o.endcapMaster >= 0) {
      int w = db.macros[o.endcapMaster].w;
      if (hi - lo < 2 * w) continue;
      put("ENDCAP_", o.endcapMaster, r, lo);
      put("ENDCAP_", o.endcapMaster, r, hi - w);
      lo += w;
      hi -= w;
    }
    if (o.tapMaster < 0 || o.distance <= 0) continue;
    int w = db.macros[o.tapMaster].w;
    // Rows alternate, so every point is within "distance" of a tap in this row or the next one.
    bool edgeRow = ri == 0 || ri + 1 == (int)yv.size() || yv[ri] - yv[ri - 1] > db.tech.sites[r.site].h || yv[ri + 1] - yv[ri] > db.tech.sites[r.site].h;
    int last = -1;
    for (int j = 0;; j++) {
      int64_t x = (int64_t)r.x + (int64_t)o.distance * j;
      if (x > hi) break;
      if (!edgeRow && (j + ri) % 2 == 0) continue;
      int xs = snapDown((int)(x - r.x), r.step) + r.x;
      xs = std::max(lo, std::min(xs, snapDown(hi - w - r.x, r.step) + r.x));
      if (xs < lo || xs + w > hi || (last >= 0 && xs < last + w)) continue;
      put("TAPCELL_", o.tapMaster, r, xs);
      last = xs;
    }
  }
  db.placeRev++;
  info("FP", 21, "placed %d endcaps and %d tap cells", ne, nt);
}

}  // namespace hue

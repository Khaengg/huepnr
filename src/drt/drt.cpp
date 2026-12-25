#include "drt/drt.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <set>

#include "grt/steiner.h"
#include "util/log.h"
#include "util/parallel.h"

namespace hue {
namespace {

// Routing grid of one level.
struct GL {
  int level = 0, layer = -1;
  bool H = true;
  int hw = 0, w = 0, sp = 0, pitch = 0;
  std::vector<int> T, C;         // track positions, crossing positions along the tracks
  std::vector<int> up, dn;       // per crossing: track index on the level above / below, or -1
  std::vector<int> t2up, t2dn;   // per track: crossing index on the level above / below
  std::vector<int> tg, cg;       // tile of a track (across) and of a crossing (along)
  std::vector<int> tOff, cOff;   // index inside the tile
  std::vector<int> tCnt, cCnt;   // number of tracks / crossings per tile
  size_t base = 0;
  int nt = 0, nc = 0;
  size_t id(int t, int c) const { return base + (size_t)t * nc + c; }
  Point at(int t, int c) const { return H ? Point(C[c], T[t]) : Point(T[t], C[c]); }
  Rect jog(int t, int c) const { return H ? Rect(C[c] - hw, T[t] - hw, C[c] + hw, T[t + 1] + hw) : Rect(T[t] - hw, C[c] - hw, T[t + 1] + hw, C[c] + hw); }
};

// A cut of the same net counts like this many conflicts.
const int kOwnCut = 4;
// Price of wire against the preferred direction.
const float kJog = 4.f;
// Price of a conflict per length of wire, in the first round and in the rounds that repair it.
const float kConfFirst = 8.f, kConfRepair = 16.f;
// Price of a place where violations were seen before.
const float kPast = 8.f;
// Both prices grow from round to round.
const float kConfGrowth = 1.05f, kPastGrowth = 0.1f;
// After this many rounds without progress wires may change the track on every level. Where two cuts on
// neighbouring tracks are too close, a wire has no other way to the next track.
const int kStallJogs = 4;
// After this many the routes of the best round come back, at most this often in a row.
const int kStallBack = 6, kBacks = 3;
// Below this number of violations the nets next to them move as well.
const int kFewViolations = 200;
// Price of blocking the entry of another pin, in via costs.
const float kReserve = 0.3f;
const int kReserveUnits = 12;
// Extra price outside the guide, and how many tiles around it are open.
const float kOutside = 0.1f, kOutsideTile = 0.05f;
const int kGrow = 3;

struct Ap {                      // a way to enter a pin
  int l = 0, t = 0, c = 0;       // node on a routable level
  int via = -1;                  // via down to the pin, or -1 when the node lies on the pin
  Point p;                       // via position; a short wire leads from here to the node
  float cost = 0;
  int id = -1;                   // number of its conflict counters
};

struct Node { int l, t, c; };

// Queue of the path search. Entries go into buckets of similar cost, which is much faster than a heap,
// and paths differ from the best one by less than a bucket. The newest entry of a bucket comes first.
class SearchQueue {
 public:
  struct Entry { float f, g; int k, l, t, c, next; };
  SearchQueue() : head_(kBuckets, -1), bits_(kBuckets / 64, 0) {}
  void reset(float width) {
    for (size_t w = 0; w < bits_.size(); w++) if (bits_[w]) {
      for (int b = 0; b < 64; b++) if (bits_[w] >> b & 1) head_[w * 64 + b] = -1;
      bits_[w] = 0;
    }
    pool_.clear();
    far_.clear();
    inv_ = 1.f / width;
    now_ = -1;
  }
  // Changes the order: f(entry) is the new estimate of every waiting entry.
  template <class F> void rekey(F&& f) {
    std::vector<int> all(far_);
    for (size_t w = 0; w < bits_.size(); w++) for (uint64_t m = bits_[w]; m; m &= m - 1) {
      int& h = head_[w * 64 + __builtin_ctzll(m)];
      for (int i = h; i >= 0; i = pool_[i].next) all.push_back(i);
      h = -1;
    }
    std::fill(bits_.begin(), bits_.end(), 0);
    far_.clear();
    int64_t lo = INT64_MAX;
    for (int i : all) { pool_[i].f = f(pool_[i]); lo = std::min(lo, bucket(pool_[i].f)); }
    now_ = all.empty() ? -1 : lo;
    for (int i : all) put(i);
  }
  void push(float f, float g, int k, int l, int t, int c) {
    pool_.push_back({f, g, k, l, t, c, -1});
    put((int)pool_.size() - 1);
  }
  bool pop(Entry& e) {
    for (;;) {
      int64_t b = next();
      if (b < 0) {
        if (far_.empty()) return false;
        now_ = bucket(pool_[far_[0]].f);
        refill();
        continue;
      }
      now_ = b;
      size_t h = b % kBuckets;
      e = pool_[head_[h]];
      head_[h] = e.next;
      if (e.next < 0) bits_[h / 64] &= ~(1ull << (h % 64));
      if (!far_.empty()) refill();
      return true;
    }
  }

 private:
  static constexpr int kBuckets = 4096;
  std::vector<Entry> pool_;
  std::vector<int> head_;
  std::vector<uint64_t> bits_;
  std::vector<int> far_;  // entries beyond the last bucket, as a heap
  float inv_ = 1;
  int64_t now_ = -1;
  int64_t bucket(float f) const { return (int64_t)(f * inv_); }
  void put(int i) {
    int64_t b = std::max(now_, bucket(pool_[i].f));
    if (now_ < 0 || b >= now_ + kBuckets) { far_.push_back(i); std::push_heap(far_.begin(), far_.end(), [&](int a, int c) { return later(a, c); }); return; }
    size_t h = b % kBuckets;
    pool_[i].next = head_[h];
    head_[h] = i;
    bits_[h / 64] |= 1ull << (h % 64);
  }
  bool later(int a, int b) const { return pool_[a].f != pool_[b].f ? pool_[a].f > pool_[b].f : a > b; }
  void refill() {
    while (!far_.empty() && bucket(pool_[far_[0]].f) < now_ + kBuckets) {
      std::pop_heap(far_.begin(), far_.end(), [&](int a, int c) { return later(a, c); });
      int i = far_.back();
      far_.pop_back();
      put(i);
    }
  }
  // Number of the first bucket in use, starting from the current one, or -1.
  int64_t next() const {
    if (now_ < 0) return -1;
    const size_t s = now_ % kBuckets, W = bits_.size();
    for (size_t n = 0; n <= W; n++) {
      size_t w = (s / 64 + n) % W;
      uint64_t m = bits_[w];
      if (n == 0) m &= ~0ull << (s % 64);
      if (n == W) m &= s % 64 ? ~(~0ull << (s % 64)) : 0;
      if (m) return now_ + (int64_t)((w * 64 + __builtin_ctzll(m) + kBuckets - s) % kBuckets);
    }
    return -1;
  }
};

struct Scratch {
  std::vector<int> blk;          // per level and tile: block number or -1
  std::vector<int> used;
  std::vector<int> base;         // per block: first node
  std::vector<float> fac;        // per block: cost factor
  std::vector<float> g;
  std::vector<uint8_t> from;
  std::vector<uint32_t> st;
  std::vector<int> apAt;         // per node: target access point or -1
  uint32_t stamp = 0;
  std::vector<uint8_t> own;      // per node: cuts of the same net too close for a via down from here
  std::vector<int> ownAt;
  std::vector<std::pair<int, int>> ownAp;  // the same for access points
  SearchQueue queue;
  int64_t pops = 0;
};

class DRouter {
 public:
  DRouter(Db& db, const DrtOptions& o) : db_(db), T_(db.tech), opt_(o) {}
  DrtResult run();

 private:
  Db& db_;
  const Tech& T_;
  DrtOptions opt_;
  int lo_ = 0, hi_ = 0;          // routable levels
  std::vector<GL> G_;            // by level
  std::vector<int> dv_;          // default via from level l to l + 1
  std::vector<int> cutPitch_;    // smallest centre distance of two cuts above level l
  // What is in the way: fixed metal, routed metal, reserved pin entries, and history. Every node has
  // one counter of each kind for the wire piece to the next crossing, for the via down, and for the jog
  // to the next track (against the preferred direction). Access points have their own counters.
  enum Kind { kFixed, kRouted, kReserved, kHistory };
  struct Counters { uint8_t w[4], v[4], j[4]; };
  static bool any(const uint8_t* x) { uint32_t u; memcpy(&u, x, 4); return u != 0; }
  std::vector<Counters> C_;
  std::vector<uint8_t> ap_[4];
  int jogMax_ = 0;               // highest level with jogs; all levels once the rounds make no progress
  LayerShapes fixed_;
  int tile_ = 0, ntx_ = 0, nty_ = 0;
  float viaCost_ = 0, conf_ = 0, hist_ = 0, resv_ = 0;
  int unit_ = 0;
  std::vector<std::vector<Ap>> aps_;   // per database pin
  LayerShapes apS_;                    // metal of all access points, obj = Ap::id
  std::vector<char> want_;             // nets to route
  std::vector<int> fails_;
  int noAccess_ = 0;

  void makeGrid();
  void chooseVias();
  void stamp(int level, const Rect& r, bool hard, int d) { stampTo(level, r, hard ? kFixed : kRouted, d, r.minDim()); }
  void stampTo(int level, const Rect& r, Kind f, int d, int ruleWidth);
  void reserve(int net, int sign);  // keeps other nets away from the few places where a pin can be entered
  void stampCut(int level, const Rect& r, bool hard, int d);  // cuts between level and level + 1
  template <class F> void viasNear(int level, const Rect& r, F&& f) const;
  void stampNet(int net, int d) { stampMetal(net, d); listNet(net, d); }
  void stampMetal(int net, int d);
  void listNet(int net, int d);         // keeps at_ up to date
  void stampPins(int net, int d);
  void stampAll(const std::vector<int>& nets);  // routes of many nets at once
  // 255 is sticky, so a saturated counter never goes back to a wrong value.
  static uint8_t sum(uint8_t v, int d) {
    int x = v + d;
    return (uint8_t)(v == 255 || x > 255 ? 255 : x < 0 ? 0 : x);
  }
  void add(uint8_t& v, int d) {
    if (!shared_) { v = sum(v, d); return; }
    uint8_t o = __atomic_load_n(&v, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(&v, &o, sum(o, d), true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
  }
  bool shared_ = false;                 // several threads add at the moment
  bool viaClash(const Rect& pad, const Rect& r, const Layer& L, int rw) const;
  void closeBorder();
  void makeAccess();
  void accessFor(int pin, std::vector<Ap>& out);
  int apMetal(const Ap& a, Rect r[3]) const;
  bool fixedClash(int layer, const Rect& r, int net) const;
  void netRegion(int net, int grow, Scratch& s, Rect& box) const;
  std::vector<std::vector<int>> at_;   // nets with routed metal, per level and tile
  void addCells(int level, const Rect& r, std::vector<int>& cells) const;
  void netCells(int net, std::vector<int>& cells) const;
  void netShapes(int net, std::vector<std::pair<int, Rect>>& s, Rect& box) const;
  bool shapesClash(const std::vector<std::pair<int, Rect>>& a, const std::vector<std::pair<int, Rect>>& b, const Rect& boxB) const;
  bool routeNet(int net, Scratch& s, int grow, bool allowHard);
  int loc(const Scratch& s, int l, int t, int c) const {
    const GL& g = G_[l];
    int tl = g.H ? g.tg[t] * ntx_ + g.cg[c] : g.cg[c] * ntx_ + g.tg[t];
    int b = s.blk[(size_t)(l - lo_) * ntx_ * nty_ + tl];
    if (b < 0) return -1;
    return s.base[b] + g.tOff[t] * g.cCnt[g.cg[c]] + g.cOff[c];
  }
  float facAt(const Scratch& s, int l, int t, int c) const {
    const GL& g = G_[l];
    int tl = g.H ? g.tg[t] * ntx_ + g.cg[c] : g.cg[c] * ntx_ + g.tg[t];
    int b = s.blk[(size_t)(l - lo_) * ntx_ * nty_ + tl];
    return b < 0 ? 1.f : s.fac[b];
  }
  void ownCut(Scratch& s, int level, const Rect& r) const;
  float apCost(const Scratch& s, const Ap& a) const;
  void finishNet(int net, const std::vector<std::vector<Node>>& paths, const std::vector<Ap>& used);
  void repairNet(int net);
  template <class F> void fixArea(int net, int level, std::vector<Rect>& v, const std::vector<Rect>& pins, F&& patch) const;
  template <class F> void fillNotches(int level, std::vector<Rect>& v, const std::vector<Rect>& pins, F&& patch) const;
  int conflictsOf(int net, int level, const Rect& r) const;
  void routeBatch(const std::vector<int>& nets, int grow, std::vector<Scratch>& scr);
  void addHistory(const DrcViolation& v);
};

void DRouter::makeGrid() {
  int L = T_.numRouting();
  int top = 0, bot = 99;
  for (int v : {opt_.maxLevel, opt_.clkMaxLevel}) if (v > 0) top = std::max(top, v);
  for (int v : {opt_.minLevel, opt_.clkMinLevel}) if (v > 0) bot = std::min(bot, v);
  lo_ = bot == 99 ? std::min(2, L - 1) : bot;
  hi_ = top == 0 ? L : std::min(top, L);
  G_.assign(L + 2, {});
  auto coords = [&](int l) {
    std::vector<int> v;
    const Layer& Y = T_.rl(l);
    for (auto& g : db_.tracks) if (g.layer == Y.idx && g.vertical != Y.horizontal) for (int k = 0; k < g.count; k++) v.push_back(g.start + k * g.step);
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    int a = Y.horizontal ? db_.die.ly : db_.die.lx, b = Y.horizontal ? db_.die.hy : db_.die.hx;
    std::vector<int> r;
    for (int x : v) if (x - Y.width / 2 >= a && x + Y.width / 2 <= b) r.push_back(x);
    return r;
  };
  std::vector<std::vector<int>> tr(L + 2);
  for (int l = 1; l <= L; l++) tr[l] = coords(l);
  size_t base = 0;
  int p2 = T_.rl(std::min(L, lo_ + 1)).pitch();
  tile_ = 15 * p2;
  ntx_ = std::max(1, (db_.die.w() + tile_ - 1) / tile_);
  nty_ = std::max(1, (db_.die.h() + tile_ - 1) / tile_);
  for (int l = lo_; l <= hi_; l++) {
    GL& g = G_[l];
    const Layer& Y = T_.rl(l);
    g.level = l;
    g.layer = Y.idx;
    g.H = Y.horizontal;
    g.w = Y.width;
    g.hw = Y.width / 2;
    g.pitch = Y.pitch();
    g.sp = Y.spacingFor(Y.width, 0);
    g.T = tr[l];
    if (g.T.empty()) fail("DRT", 1, "layer %s has no tracks", Y.name.c_str());
    std::vector<int> c;
    for (int k : {l - 1, l + 1}) if (k >= 1 && k <= (k < l ? L : hi_) && T_.rl(k).horizontal != Y.horizontal) c.insert(c.end(), tr[k].begin(), tr[k].end());
    std::sort(c.begin(), c.end());
    c.erase(std::unique(c.begin(), c.end()), c.end());
    int a = g.H ? db_.die.lx : db_.die.ly, b = g.H ? db_.die.hx : db_.die.hy;
    for (int x : c) if (x - g.hw >= a && x + g.hw <= b) g.C.push_back(x);
    g.nt = (int)g.T.size();
    g.nc = (int)g.C.size();
    g.base = base;
    base += (size_t)g.nt * g.nc;
  }
  auto indexOf = [](const std::vector<int>& v, int x) { auto it = std::lower_bound(v.begin(), v.end(), x); return it != v.end() && *it == x ? (int)(it - v.begin()) : -1; };
  for (int l = lo_; l <= hi_; l++) {
    GL& g = G_[l];
    g.up.assign(g.nc, -1);
    g.dn.assign(g.nc, -1);
    bool u = l < hi_ && T_.rl(l + 1).horizontal != g.H, d = l > lo_ && T_.rl(l - 1).horizontal != g.H;
    for (int c = 0; c < g.nc; c++) { if (u) g.up[c] = indexOf(G_[l + 1].T, g.C[c]); if (d) g.dn[c] = indexOf(G_[l - 1].T, g.C[c]); }
    g.t2up.assign(g.nt, -1);
    g.t2dn.assign(g.nt, -1);
    for (int t = 0; t < g.nt; t++) { if (u) g.t2up[t] = indexOf(G_[l + 1].C, g.T[t]); if (d) g.t2dn[t] = indexOf(G_[l - 1].C, g.T[t]); }
    int ox = db_.die.lx, oy = db_.die.ly;
    int nT = g.H ? nty_ : ntx_, nC = g.H ? ntx_ : nty_;
    g.tCnt.assign(nT, 0);
    g.cCnt.assign(nC, 0);
    g.tg.resize(g.nt); g.tOff.resize(g.nt); g.cg.resize(g.nc); g.cOff.resize(g.nc);
    for (int t = 0; t < g.nt; t++) { int k = std::min(nT - 1, (g.T[t] - (g.H ? oy : ox)) / tile_); g.tg[t] = k; g.tOff[t] = g.tCnt[k]++; }
    for (int c = 0; c < g.nc; c++) { int k = std::min(nC - 1, (g.C[c] - (g.H ? ox : oy)) / tile_); g.cg[c] = k; g.cOff[c] = g.cCnt[k]++; }
  }
  jogMax_ = std::min(hi_, lo_ + 2);
  C_.assign(base, Counters{});
  at_.assign((size_t)(hi_ + 1) * ntx_ * nty_, {});
  unit_ = p2;
  viaCost_ = 4.f * p2;
  if (opt_.verbose) info("DRT", 2, "routing levels %s to %s, %.1f M grid nodes", T_.rl(lo_).name.c_str(), T_.rl(hi_).name.c_str(), base * 1e-6);
}

// The via that stays closest to the wires of both layers.
void DRouter::chooseVias() {
  int L = T_.numRouting();
  dv_.assign(L + 2, -1);
  cutPitch_.assign(L + 2, 0);
  for (int l = std::max(1, lo_ - 1); l < hi_; l++) {
    double best = 1e18;
    const Layer &A = T_.rl(l), &B = T_.rl(l + 1);
    for (size_t i = 0; i < T_.vias.size(); i++) {
      const ViaDef& v = T_.vias[i];
      if (v.fromDef || v.bot != A.idx || v.top != B.idx || v.cutR.size() != 1) continue;
      int pa = A.horizontal ? v.botBox.h() : v.botBox.w(), pb = B.horizontal ? v.topBox.h() : v.topBox.w();
      double c = std::max(0, pa - A.width) + std::max(0, pb - B.width) + 1e-7 * (double)(v.botBox.area() + v.topBox.area()) / A.width + (v.isDefault ? 0 : 1000);
      if (c < best) { best = c; dv_[l] = (int)i; }
    }
    if (dv_[l] >= 0) cutPitch_[l] = T_.vias[dv_[l]].cutBox.maxDim() + T_.layers[T_.cuts[l]].spacing;
    if (dv_[l] < 0) fail("DRT", 3, "no via between %s and %s in the technology", A.name.c_str(), B.name.c_str());
  }
}

bool DRouter::viaClash(const Rect& p, const Rect& r, const Layer& L, int rw) const {
  int dx = gapX(p, r), dy = gapY(p, r);
  if (dx == 0 && dy == 0) return true;
  int prl = dx == 0 ? std::min(p.hx, r.hx) - std::max(p.lx, r.lx) : dy == 0 ? std::min(p.hy, r.hy) - std::max(p.ly, r.ly) : -1;
  int s = L.spacingFor(std::max(p.minDim(), rw), prl);
  return (double)dx * dx + (double)dy * dy < (double)s * s;
}

void DRouter::stampTo(int l, const Rect& r, Kind f, int d, int rw) {
  if (l < 1 || l > hi_) return;
  const Layer& Y = T_.rl(l);
  if (l >= lo_) {
    GL& g = G_[l];
    // Wires.
    int plo = g.H ? r.ly : r.lx, phi = g.H ? r.hy : r.hx, alo = g.H ? r.lx : r.ly, ahi = g.H ? r.hx : r.hy;
    int s1 = Y.spacingFor(std::max(rw, g.w), ahi - alo), s0 = Y.spacingFor(std::max(rw, g.w), -1);
    int t0 = (int)(std::upper_bound(g.T.begin(), g.T.end(), plo - g.hw - s1) - g.T.begin());
    int t1 = (int)(std::lower_bound(g.T.begin(), g.T.end(), phi + g.hw + s1) - g.T.begin());
    for (int t = t0; t < t1; t++) {
      int dy = std::max({0, plo - (g.T[t] + g.hw), g.T[t] - g.hw - phi});
      double ext = dy == 0 ? s0 : dy < s0 ? std::sqrt((double)s0 * s0 - (double)dy * dy) : 0;
      double a = alo - g.hw - ext, b = ahi + g.hw + ext;
      // Pieces (c, c + 1) that reach into the open interval (a, b).
      int c0 = (int)(std::upper_bound(g.C.begin(), g.C.end(), a, [](double x, int y) { return x < y; }) - g.C.begin()) - 1;
      int c1 = (int)(std::lower_bound(g.C.begin(), g.C.end(), b, [](int x, double y) { return x < y; }) - g.C.begin()) - 1;
      c0 = std::max(c0, 0);
      c1 = std::min(c1, g.nc - 2);
      size_t q = g.id(t, 0);
      for (int c = c0; c <= c1; c++) add(C_[q + c].w[f], d);
    }
    {
      int sj = Y.spacingFor(std::max(rw, g.w), r.maxDim());
      int c0 = (int)(std::upper_bound(g.C.begin(), g.C.end(), alo - g.hw - sj) - g.C.begin()), c1 = (int)(std::lower_bound(g.C.begin(), g.C.end(), ahi + g.hw + sj) - g.C.begin());
      int j0 = std::max(0, t0 - 1), j1 = std::min(g.nt - 1, t1);
      for (int t = j0; t < j1; t++) for (int c = c0; c < c1; c++) if (viaClash(g.jog(t, c), r, Y, rw)) add(C_[g.id(t, c)].j[f], d);
    }
  }
  if (f != kFixed && !ap_[f].empty()) {
    const auto& A = apS_.s[Y.idx];
    apS_.idx[Y.idx].query(r.bloat(Y.maxSpacing()), [&](int i) { if (viaClash(A[i].r, r, Y, rw)) add(ap_[f][A[i].obj], d); });
  }
  // Vias whose upper pad (from below) or lower pad (to the level above) is on this layer.
  int sx = Y.maxSpacing() == 0 ? 0 : Y.spacingFor(std::max(rw, Y.width), r.maxDim());
  for (int k = 0; k < 2; k++) {
    int ul = k == 0 ? l : l + 1;  // level of the node that owns the via
    if (ul < lo_ || ul > hi_ || ul - 1 < 1 || dv_[ul - 1] < 0) continue;
    if (k == 1 && l < lo_) continue;  // pads on the pin layer are handled by pin access
    const ViaDef& v = T_.vias[dv_[ul - 1]];
    const Rect& pad = k == 0 ? v.topBox : v.botBox;
    const GL& g = G_[ul];
    int x0 = r.lx - sx - pad.hx, x1 = r.hx + sx - pad.lx, y0 = r.ly - sx - pad.hy, y1 = r.hy + sx - pad.ly;
    int plo = g.H ? y0 : x0, phi = g.H ? y1 : x1, alo = g.H ? x0 : y0, ahi = g.H ? x1 : y1;
    int t0 = (int)(std::lower_bound(g.T.begin(), g.T.end(), plo) - g.T.begin()), t1 = (int)(std::upper_bound(g.T.begin(), g.T.end(), phi) - g.T.begin());
    int c0 = (int)(std::lower_bound(g.C.begin(), g.C.end(), alo) - g.C.begin()), c1 = (int)(std::upper_bound(g.C.begin(), g.C.end(), ahi) - g.C.begin());
    for (int t = t0; t < t1; t++)
      for (int c = c0; c < c1; c++) {
        if (ul > lo_ && g.dn[c] < 0) continue;
        Point p = g.at(t, c);
        if (viaClash(pad.shift(p.x, p.y), r, Y, rw)) add(C_[g.id(t, c)].v[f], d);
      }
  }
}

void DRouter::stampCut(int l, const Rect& r, bool hard, int d) {
  if (l + 1 < lo_ || l + 1 > hi_ || dv_[l] < 0) return;
  const Layer& C = T_.layers[T_.cuts[l]];
  const Kind f = hard ? kFixed : kRouted;
  int s = C.spacing;
  if (!hard && !ap_[kRouted].empty()) {
    const auto& A = apS_.s[C.idx];
    apS_.idx[C.idx].query(r.bloat(s), [&](int i) {
      double dx = gapX(A[i].r, r), dy = gapY(A[i].r, r);
      if (dx * dx + dy * dy < (double)s * s) add(ap_[kRouted][A[i].obj], d);
    });
  }
  viasNear(l, r, [&](int t, int c) { add(C_[G_[l + 1].id(t, c)].v[f], d); });
}

// Calls f(track, crossing) for the nodes above cut level l whose via down comes too close to a cut.
template <class F>
void DRouter::viasNear(int l, const Rect& r, F&& f) const {
  int ul = l + 1;
  if (ul < lo_ || ul > hi_ || dv_[l] < 0) return;
  const int s = T_.layers[T_.cuts[l]].spacing;
  const Rect& cut = T_.vias[dv_[l]].cutBox;
  const GL& g = G_[ul];
  int x0 = r.lx - s - cut.hx, x1 = r.hx + s - cut.lx, y0 = r.ly - s - cut.hy, y1 = r.hy + s - cut.ly;
  int plo = g.H ? y0 : x0, phi = g.H ? y1 : x1, alo = g.H ? x0 : y0, ahi = g.H ? x1 : y1;
  int t0 = (int)(std::upper_bound(g.T.begin(), g.T.end(), plo) - g.T.begin()), t1 = (int)(std::lower_bound(g.T.begin(), g.T.end(), phi) - g.T.begin());
  int c0 = (int)(std::upper_bound(g.C.begin(), g.C.end(), alo) - g.C.begin()), c1 = (int)(std::lower_bound(g.C.begin(), g.C.end(), ahi) - g.C.begin());
  for (int t = t0; t < t1; t++)
    for (int c = c0; c < c1; c++) {
      if (ul > lo_ && g.dn[c] < 0) continue;
      Point p = g.at(t, c);
      Rect q = cut.shift(p.x, p.y);
      double dx = gapX(q, r), dy = gapY(q, r);
      if (dx * dx + dy * dy < (double)s * s) f(t, c);
    }
}

void DRouter::stampMetal(int n, int d) {
  const Net& N = db_.nets[n];
  for (auto& w : N.wires) stamp(T_.layers[w.layer].level, w.rect(), false, d);
  for (auto& p : N.patches) stamp(T_.layers[p.layer].level, p.r, false, d);
  for (auto& v : N.vias) {
    const ViaDef& D = T_.vias[v.via];
    int l = T_.layers[D.bot].level;
    stamp(l, D.botBox.shift(v.p.x, v.p.y), false, d);
    stamp(l + 1, D.topBox.shift(v.p.x, v.p.y), false, d);
    for (auto& c : D.cutR) stampCut(l, c.shift(v.p.x, v.p.y), false, d);
  }
}

void DRouter::stampAll(const std::vector<int>& nets) {
  shared_ = true;
  parallelDynamic((int)nets.size(), [&](int i, int) { stampMetal(nets[i], 1); }, 16);
  shared_ = false;
  for (int n : nets) listNet(n, 1);
}

void DRouter::listNet(int n, int d) {
  std::vector<std::pair<int, Rect>> s;
  std::vector<int> cells;
  Rect box;
  netShapes(n, s, box);
  for (auto& q : s) if (T_.layers[q.first].isRouting()) addCells(T_.layers[q.first].level, q.second, cells);
  std::sort(cells.begin(), cells.end());
  cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
  for (int k : cells) {
    auto& v = at_[k];
    if (d > 0) { v.push_back(n); continue; }
    auto i = std::find(v.begin(), v.end(), n);
    if (i != v.end()) { *i = v.back(); v.pop_back(); }
  }
}

void DRouter::stampPins(int n, int d) {
  std::vector<LShape> s;
  for (int p : db_.nets[n].pins) {
    s.clear();
    db_.pinShapes(p, s);
    for (auto& q : s) {
      const Layer& L = T_.layers[q.layer];
      if (L.isRouting() && L.level >= lo_) stamp(L.level, q.r, true, d);
      else if (L.isCut()) stampCut(L.level, q.r, true, d);
    }
  }
}

void DRouter::reserve(int n, int sign) {
  for (int p : db_.nets[n].pins) {
    auto& A = aps_[p];
    // Entries that share the via position count once, by the number of nodes they lead to.
    std::vector<std::pair<const Ap*, int>> u;
    int all = 0;
    for (auto& a : A) {
      if (a.via < 0) continue;
      all++;
      bool dup = false;
      for (auto& b : u) if (b.first->p == a.p && b.first->via == a.via) { b.second++; dup = true; }
      if (!dup) u.emplace_back(&a, 1);
    }
    for (auto& a : u) if (int w = std::max(1, kReserveUnits * a.second / all)) stampTo(a.first->l, T_.vias[a.first->via].topBox.shift(a.first->p.x, a.first->p.y), kReserved, sign * w, 0);
  }
}

bool DRouter::fixedClash(int layer, const Rect& r, int net) const {
  const Layer& L = T_.layers[layer];
  bool bad = false;
  int m = L.isCut() ? L.spacing : L.spacingFor(std::max(L.width, r.minDim()), 0);
  // Wide shapes can ask for more than the default spacing.
  int ms = L.isCut() ? m : L.maxSpacing();
  fixed_.idx[layer].query(r.bloat(ms), [&](int i) {
    if (bad) return;
    const DShape& q = fixed_.s[layer][i];
    if (q.net == net) return;
    if (L.isCut()) { double dx = gapX(q.r, r), dy = gapY(q.r, r); if (dx * dx + dy * dy < (double)m * m) bad = true; }
    else if (viaClash(r, q.r, L, q.ruleWidth())) bad = true;
  });
  return bad;
}

// Metal of an access point on the level of its node: via pad, piece across the tracks, piece along them.
int DRouter::apMetal(const Ap& a, Rect r[3]) const {
  int k = 0;
  const GL& g = G_[a.l];
  if (a.via >= 0) r[k++] = T_.vias[a.via].topBox.shift(a.p.x, a.p.y);
  int al = g.H ? a.p.x : a.p.y, ac = g.H ? a.p.y : a.p.x, tt = g.T[a.t], cc = g.C[a.c];
  auto put = [&](int a0, int a1, int c0, int c1) { r[k++] = g.H ? Rect(a0 - g.hw, c0 - g.hw, a1 + g.hw, c1 + g.hw) : Rect(c0 - g.hw, a0 - g.hw, c1 + g.hw, a1 + g.hw); };
  if (ac != tt) put(al, al, std::min(ac, tt), std::max(ac, tt));
  if (al != cc) put(std::min(al, cc), std::max(al, cc), tt, tt);
  return k;
}

void DRouter::accessFor(int pin, std::vector<Ap>& out) {
  std::vector<LShape> s;
  db_.pinShapes(pin, s);
  int net = db_.pins[pin].net;
  std::map<int, std::vector<Rect>> byLevel;
  for (auto& q : s) if (T_.layers[q.layer].isRouting()) byLevel[T_.layers[q.layer].level].push_back(q.r);
  auto range = [](const std::vector<int>& v, int a, int b, int& i0, int& i1) {
    i0 = (int)(std::lower_bound(v.begin(), v.end(), a) - v.begin());
    i1 = (int)(std::upper_bound(v.begin(), v.end(), b) - v.begin());
  };
  for (auto& kv : byLevel) {
    int lp = kv.first;
    auto& R = kv.second;
    if (lp >= lo_ && lp <= hi_) {  // straight onto the pin
      const GL& g = G_[lp];
      for (auto& r : R) {
        int plo = g.H ? r.ly : r.lx, phi = g.H ? r.hy : r.hx, alo = g.H ? r.lx : r.ly, ahi = g.H ? r.hx : r.hy;
        int t0, t1, c0, c1;
        range(g.T, plo + g.hw, phi - g.hw, t0, t1);
        if (t0 >= t1) range(g.T, plo, phi, t0, t1);
        range(g.C, alo + g.hw, ahi - g.hw, c0, c1);
        if (c0 >= c1) range(g.C, alo, ahi, c0, c1);
        int tm = std::max(1, (t1 - t0 + 5) / 6), cm = std::max(1, (c1 - c0 + 5) / 6);
        for (int t = t0; t < t1; t += tm) for (int c = c0; c < c1; c += cm) out.push_back({lp, t, c, -1, g.at(t, c), 0});
        if (c0 >= c1 && g.nc > 0) {
          // Shorter than the distance between two crossings: walk to the closest one on each side.
          int m = (alo + ahi) / 2;
          for (int c : {c0 - 1, c0}) if (c >= 0 && c < g.nc) for (int t = t0; t < t1; t += tm) out.push_back({lp, t, c, -1, g.H ? Point(m, g.T[t]) : Point(g.T[t], m), (float)std::abs(g.C[c] - m)});
        }
      }
      if (!out.empty()) continue;
    }
    int ul = lp + 1;
    if (ul < lo_ || ul > hi_) continue;
    // A via from the level above.
    const GL& g = G_[ul];
    const Layer &A = T_.rl(lp), &B = T_.rl(ul), &C = T_.layers[T_.cuts[lp]];
    Rect box = Rect::empty();
    for (auto& r : R) box.merge(r);
    int plo = g.H ? box.ly : box.lx, phi = g.H ? box.hy : box.hx, alo = g.H ? box.lx : box.ly, ahi = g.H ? box.hx : box.hy;
    int t0, t1;
    range(g.T, plo, phi, t0, t1);
    // Best via at a place, -1 when none is legal.
    auto viaAt = [&](int along, int across, float& bc) {
      Point p = g.H ? Point(along, across) : Point(across, along);
      int bv = -1;
      bc = 1e9;
      for (size_t i = 0; i < T_.vias.size(); i++) {
        const ViaDef& v = T_.vias[i];
        if (v.fromDef || v.bot != A.idx || v.top != B.idx || v.cutR.size() != 1) continue;
        Rect cut = v.cutBox.shift(p.x, p.y), pad = v.botBox.shift(p.x, p.y), top = v.topBox.shift(p.x, p.y);
        if (!coveredBy(cut, R)) continue;
        float cost = 0;
        if (!coveredBy(pad, R)) {
          if (fixedClash(A.idx, pad, net)) continue;
          // The pad may not leave a slot next to the metal of its own pin.
          bool slot = false;
          int sp = A.spacingFor(A.width, 0);
          for (auto& r : R) {
            double dx = gapX(pad, r), dy = gapY(pad, r);
            if ((dx > 0 || dy > 0) && dx * dx + dy * dy < (double)sp * sp) slot = true;
          }
          if (slot) continue;
          cost += 0.6f * viaCost_;
        }
        if (fixedClash(B.idx, top, net) || fixedClash(C.idx, cut, net)) continue;
        cost += 0.2f * std::max(0, (g.H ? top.h() : top.w()) - g.w);
        if (cost < bc) { bc = cost; bv = (int)i; }
      }
      return bv;
    };
    int c0, c1;
    range(g.C, alo, ahi, c0, c1);
    size_t before = out.size();
    float vc;
    for (int t = t0; t < t1; t++) for (int c = c0; c < c1; c++) { int v = viaAt(g.C[c], g.T[t], vc); if (v >= 0) out.push_back({ul, t, c, v, g.at(t, c), vc}); }
    if (out.size() - before >= 3) continue;
    // Too few crossings on the pin: line the cut up with the pin shapes and walk to a crossing.
    const int grid = std::max(1, T_.mfgGrid);
    int cw = 0, chh = 0;
    for (size_t i = 0; i < T_.vias.size(); i++) if (!T_.vias[i].fromDef && T_.vias[i].bot == A.idx && T_.vias[i].cutR.size() == 1) {
      const Rect& q = T_.vias[i].cutBox;
      cw = (g.H ? q.w() : q.h()) / 2;
      chh = (g.H ? q.h() : q.w()) / 2;
      break;
    }
    auto snap = [&](int a) { return (a + grid / 2) / grid * grid; };
    std::vector<int> al, ac;
    for (auto& r : R) {
      int a = g.H ? r.lx : r.ly, b = g.H ? r.hx : r.hy, e = g.H ? r.ly : r.lx, f = g.H ? r.hy : r.hx;
      for (int x : {(a + b) / 2, a + cw, b - cw}) if (x >= alo && x <= ahi) al.push_back(snap(x));
      if (t0 >= t1) for (int x : {(e + f) / 2, e + chh, f - chh}) if (x >= plo && x <= phi) ac.push_back(snap(x));
    }
    for (int a = alo; a <= ahi; a += std::max(grid, g.pitch / 6 / grid * grid)) al.push_back(snap(a));
    for (int t = t0; t < t1; t++) ac.push_back(g.T[t]);
    for (auto* v : {&al, &ac}) { std::sort(v->begin(), v->end()); v->erase(std::unique(v->begin(), v->end()), v->end()); }
    auto add1 = [&](int along, int across, int v, float cost, int t, int c) {
      if (t < 0 || t >= g.nt || c < 0 || c >= g.nc || std::abs(g.C[c] - along) > g.pitch) return false;
      Ap a{ul, t, c, v, g.H ? Point(along, across) : Point(across, along), cost + 0.25f * viaCost_ + std::abs(g.C[c] - along) + kJog * 0.5f * std::abs(g.T[t] - across)};
      Rect m[3];
      int k = apMetal(a, m);
      for (int i = 1; i < k; i++) if (fixedClash(B.idx, m[i], net)) return false;
      out.push_back(a);
      return true;
    };
    for (int y : ac) {
      int ty = (int)(std::lower_bound(g.T.begin(), g.T.end(), y) - g.T.begin());
      bool on = ty < g.nt && g.T[ty] == y;
      // Positions near a crossing come first, then the middle of the pin with a step to the next track.
      std::vector<std::array<int, 3>> c2;
      for (int a : al) {
        int c = (int)(std::lower_bound(g.C.begin(), g.C.end(), a) - g.C.begin());
        if (c >= g.nc || (c > 0 && a - g.C[c - 1] < g.C[c] - a)) c--;
        if (c >= 0) c2.push_back({std::abs(a - g.C[c]), a, c});
      }
      std::sort(c2.begin(), c2.end());
      if (on) {
        std::vector<int> took;
        for (auto& q : c2) {
          bool close = q[0] == 0;
          for (int b : took) if (std::abs(q[1] - b) < g.w) close = true;
          if (close || took.size() >= 3) continue;
          int v = viaAt(q[1], y, vc);
          if (v >= 0 && add1(q[1], y, v, vc, ty, q[2])) took.push_back(q[1]);
        }
      }
      int mid = INT32_MAX, mv = -1;
      float mc = 0;
      for (int a : al) if (std::abs(a - (alo + ahi) / 2) < std::abs((int64_t)mid - (alo + ahi) / 2)) { int v = viaAt(a, y, vc); if (v >= 0) { mid = a; mv = v; mc = vc; } }
      if (mv < 0) continue;
      int cr = (int)(std::lower_bound(g.C.begin(), g.C.end(), mid) - g.C.begin());
      for (int t : {ty - 1, on ? ty + 1 : ty}) for (int c : {cr - 1, cr}) add1(mid, y, mv, mc, t, c);
    }
  }
  if (out.size() > 24) {
    std::stable_sort(out.begin(), out.end(), [](const Ap& a, const Ap& b) { return a.cost < b.cost; });
    out.resize(24);
  }
}

// Tracks near the edge of the die leave room for a wire, but the pads of a via may be larger.
void DRouter::closeBorder() {
  for (int l = lo_; l <= hi_; l++) {
    if (l < 2 || dv_[l - 1] < 0) continue;
    const GL& g = G_[l];
    const ViaDef& v = T_.vias[dv_[l - 1]];
    Rect pads = v.topBox;
    pads.merge(v.botBox);
    for (int t = 0; t < g.nt; t++) for (int c = 0; c < g.nc; c++) {
      const Point p = g.at(t, c);
      if (!db_.die.contains(pads.shift(p.x, p.y))) add(C_[g.id(t, c)].v[kFixed], 1);
    }
  }
}

void DRouter::makeAccess() {
  aps_.assign(db_.pins.size(), {});
  std::vector<int> todo;
  for (size_t n = 0; n < db_.nets.size(); n++) if (want_[n]) for (int p : db_.nets[n].pins) todo.push_back(p);
  parallelDynamic((int)todo.size(), [&](int i, int) { accessFor(todo[i], aps_[todo[i]]); }, 32);
  apS_.s.assign(T_.layers.size(), {});
  int id = 0;
  for (int p : todo) for (auto& a : aps_[p]) {
    a.id = id++;
    Rect r[3];
    int k = apMetal(a, r);
    for (int i = 0; i < k; i++) apS_.s[G_[a.l].layer].push_back({r[i], db_.pins[p].net, DShape::FIXED, a.id});
    if (a.via >= 0) {
      const ViaDef& v = T_.vias[a.via];
      apS_.s[v.cut].push_back({v.cutBox.shift(a.p.x, a.p.y), db_.pins[p].net, DShape::FIXED, a.id});
      apS_.s[v.bot].push_back({v.botBox.shift(a.p.x, a.p.y), db_.pins[p].net, DShape::FIXED, a.id});
    }
  }
  apS_.index(db_);
  for (Kind f : {kRouted, kReserved, kHistory}) ap_[f].assign((size_t)id + 1, 0);
  int64_t sum = 0;
  int one = 0;
  noAccess_ = 0;
  for (int p : todo) {
    sum += (int64_t)aps_[p].size();
    if (aps_[p].size() == 1) one++;
    if (aps_[p].empty()) { if (++noAccess_ <= 10) warn("DRT", 4, "pin %s has no legal access", db_.pinName(p).c_str()); }
  }
  if (opt_.verbose) info("DRT", 5, "%d pins, %.1f access points per pin, %d with only one, %d with none", (int)todo.size(), todo.empty() ? 0.0 : (double)sum / todo.size(), one, noAccess_);
}

float DRouter::apCost(const Scratch& s, const Ap& a) const {
  if (a.via < 0 && a.cost == 0) return 0;
  float c = a.cost + (a.via >= 0 ? viaCost_ : 0) + hist_ * ap_[kHistory][a.id] * unit_ + resv_ * ap_[kReserved][a.id];
  int n = ap_[kRouted][a.id];
  for (auto& o : s.ownAp) if (o.first == a.id) n += o.second;
  if (n) c += conf_ * 1.5f * unit_ * std::min(n, 4);
  return c;
}

// Keeps the later paths of a net away from a cut of its own: no other net can resolve that conflict.
void DRouter::ownCut(Scratch& s, int l, const Rect& r) const {
  const Layer& C = T_.layers[T_.cuts[l]];
  apS_.idx[C.idx].query(r.bloat(C.spacing), [&](int i) {
    const DShape& q = apS_.s[C.idx][i];
    double dx = gapX(q.r, r), dy = gapY(q.r, r);
    if (dx * dx + dy * dy < (double)C.spacing * C.spacing) s.ownAp.emplace_back(q.obj, kOwnCut);
  });
  viasNear(l, r, [&](int t, int c) {
    int k = loc(s, l + 1, t, c);
    if (k < 0) return;
    if (!s.own[k]) s.ownAt.push_back(k);
    s.own[k] = kOwnCut;
  });
}

// Collects the blocks of the grid a net may use.
void DRouter::netRegion(int n, int grow, Scratch& s, Rect& box) const {
  const Net& N = db_.nets[n];
  size_t nt = (size_t)ntx_ * nty_;
  if (s.blk.empty()) s.blk.assign(nt * (hi_ - lo_ + 1), -1);
  for (int u : s.used) s.blk[u] = -1;
  s.used.clear();
  s.base.clear();
  s.fac.clear();
  int total = 0;
  bool ck = N.use == Use::CLOCK;
  int lmin = ck ? (opt_.clkMinLevel ? opt_.clkMinLevel : lo_) : (opt_.minLevel ? opt_.minLevel : lo_), lmax = ck ? (opt_.clkMaxLevel ? opt_.clkMaxLevel : hi_) : (opt_.maxLevel ? opt_.maxLevel : hi_);
  auto put = [&](int l, int x, int y, float f) {
    if (l < lo_ || l > hi_ || x < 0 || y < 0 || x >= ntx_ || y >= nty_) return;
    if (l > lmax) return;
    if (l < lmin) f *= 2;  // allowed for reaching pins
    size_t k = (size_t)(l - lo_) * nt + (size_t)y * ntx_ + x;
    if (s.blk[k] >= 0) { s.fac[s.blk[k]] = std::min(s.fac[s.blk[k]], f); return; }
    s.blk[k] = (int)s.base.size();
    s.used.push_back((int)k);
    s.base.push_back(total);
    s.fac.push_back(f);
    const GL& g = G_[l];
    total += g.H ? g.tCnt[y] * g.cCnt[x] : g.tCnt[x] * g.cCnt[y];
  };
  auto tx = [&](int x) { return std::max(0, std::min(ntx_ - 1, (x - db_.die.lx) / tile_)); };
  auto ty = [&](int y) { return std::max(0, std::min(nty_ - 1, (y - db_.die.ly) / tile_)); };
  for (auto& g : N.guides) {
    int l = std::max(lo_, T_.layers[g.layer].level);
    for (int y = ty(g.r.ly); y <= ty(g.r.hy - 1); y++) for (int x = tx(g.r.lx); x <= tx(g.r.hx - 1); x++) put(l, x, y, 1.f);
  }
  std::vector<int> pinTiles;
  for (int p : N.pins) for (auto& a : aps_[p]) {
    Point q = G_[a.l].at(a.t, a.c);
    int x = tx(q.x), y = ty(q.y);
    put(a.l, x, y, 1.f);
    put(a.l + 1, x, y, 1.2f);
  }
  size_t m = s.used.size();
  std::vector<int> cur(s.used.begin(), s.used.end());
  int dl = grow >= 3 ? 2 : 1;
  for (size_t i = 0; i < m; i++) {
    int k = cur[i], l = k / (int)nt + lo_, xy = k % (int)nt, x = xy % ntx_, y = xy / ntx_;
    for (int e = -grow; e <= grow; e++) for (int f = -grow; f <= grow; f++) for (int q = -dl; q <= dl; q++) {
      if (!e && !f && !q) continue;
      put(l + q, x + e, y + f, 1.f + kOutside + kOutsideTile * (std::abs(e) + std::abs(f)) + 0.4f * kOutside * std::abs(q));
    }
  }
  if ((int)s.g.size() < total) { s.g.resize(total); s.from.resize(total); s.st.assign(total, 0); s.stamp = 0; s.apAt.resize(total, -1); s.own.resize(total, 0); }
  box = Rect(0, 0, 0, 0);
}

bool DRouter::routeNet(int n, Scratch& s, int grow, bool allowHard) {
  Net& N = db_.nets[n];
  Rect dummy;
  netRegion(n, grow, s, dummy);
  std::vector<int> pins;
  for (int p : N.pins) if (!aps_[p].empty()) pins.push_back(p);
  if (pins.size() < 2) { N.routed = N.pins.size() < 2; return N.routed; }
  auto fit = opt_.fences.find(n);
  const bool hasFence = fit != opt_.fences.end() && !allowHard;
  // The move from tile a to its neighbour b crosses a fence. Tiles that the area touches count as inside.
  auto fenced = [&](int l, int ax, int ay, int bx, int by) {
    auto in = [&](const DrtOptions::Fence& f, int x, int y) {
      const Rect t(db_.die.lx + x * tile_, db_.die.ly + y * tile_, db_.die.lx + (x + 1) * tile_, db_.die.ly + (y + 1) * tile_);
      return std::any_of(f.area.begin(), f.area.end(), [&](const Rect& r) { return r.overlaps(t); });
    };
    for (auto& f : fit->second) if (l <= f.maxLevel && in(f, ax, ay) != in(f, bx, by)) return true;
    return false;
  };
  // Start from the pin closest to the middle, which keeps early paths short.
  {
    int64_t sx = 0, sy = 0;
    for (int p : pins) { Point q = db_.pinLoc(p); sx += q.x; sy += q.y; }
    Point c((int)(sx / (int64_t)pins.size()), (int)(sy / (int64_t)pins.size()));
    size_t b = 0;
    int64_t bd = INT64_MAX;
    for (size_t i = 0; i < pins.size(); i++) { int64_t d = manhattan(db_.pinLoc(pins[i]), c); if (d < bd) { bd = d; b = i; } }
    std::swap(pins[0], pins[b]);
  }
  struct Tgt { int pin; const Ap* a; int next; };
  std::vector<Tgt> tg;
  std::vector<int> marked;
  std::vector<char> done(pins.size(), 0);
  std::vector<Rect> tbox(pins.size());
  std::vector<int> tlo(pins.size(), 99), thi(pins.size(), 0);
  for (size_t i = 1; i < pins.size(); i++) {
    tbox[i] = Rect::empty();
    for (auto& a : aps_[pins[i]]) {
      int k = loc(s, a.l, a.t, a.c);
      if (k < 0) continue;
      tg.push_back({(int)i, &a, s.apAt[k]});
      if (s.apAt[k] < 0) marked.push_back(k);
      s.apAt[k] = (int)tg.size() - 1;
      tbox[i].merge(G_[a.l].at(a.t, a.c));
      tlo[i] = std::min(tlo[i], a.l);
      thi[i] = std::max(thi[i], a.l);
    }
  }
  std::vector<Node> tree;
  std::vector<std::vector<Node>> paths;
  std::vector<Ap> used;
  std::vector<std::pair<int, Rect>> ownCuts;
  std::vector<int64_t> dist(pins.size(), INT64_MAX);  // pin to tree
  std::vector<float> hv;
  bool full = false;
  size_t left = pins.size() - 1;
  bool ok = true;
  while (left > 0) {
    if (++s.stamp == 0) { std::fill(s.st.begin(), s.st.end(), 0); s.stamp = 1; }
    uint32_t st = s.stamp;
    s.queue.reset(unit_ / 16.f);
    // Aim at the pin closest to the tree; other pins count when the search runs into them.
    int aim = -1;
    if (tree.empty()) {
      int64_t bd = INT64_MAX;
      for (size_t i = 1; i < pins.size(); i++) if (!done[i]) { int64_t d = manhattan(db_.pinLoc(pins[0]), db_.pinLoc(pins[i])); if (d < bd) { bd = d; aim = (int)i; } }
    } else for (size_t i = 1; i < pins.size(); i++) if (!done[i] && (aim < 0 || dist[i] < dist[aim])) aim = (int)i;
    std::array<int, 6> b;
    auto aimAt = [&](int i) { aim = i; b = {tbox[i].lx, tbox[i].ly, tbox[i].hx, tbox[i].hy, tlo[i], thi[i]}; };
    aimAt(aim);
    auto h = [&](int l, const Point& p) {
      int dx = std::max({0, b[0] - p.x, p.x - b[2]}), dy = std::max({0, b[1] - p.y, p.y - b[3]});
      int v = l < b[4] ? b[4] - l : l > b[5] ? l - b[5] : 0;
      float e = viaCost_ * v;
      // On the level of the target, a move across the tracks needs another level and back, or jogs.
      int across = G_[l].H ? dy : dx;
      if (v == 0 && across > 0) e = std::min(viaCost_ * (b[4] == b[5] ? 2 : 1), (kJog - 1) * across);
      return ((float)(dx + dy) + e) * 1.001f;  // among equal costs the node closest to the target comes first
    };
    auto pushAt = [&](int k, int l, int t, int c, float g, uint8_t from) {
      if (s.st[k] == st && s.g[k] <= g) return;
      s.st[k] = st;
      s.g[k] = g;
      s.from[k] = from;
      s.queue.push(g + h(l, G_[l].at(t, c)), g, k, l, t, c);
    };
    auto push = [&](int l, int t, int c, float g, uint8_t from) { int k = loc(s, l, t, c); if (k >= 0) pushAt(k, l, t, c, g, from); };
    bool first = tree.empty();
    if (first) for (size_t i = 0; i < aps_[pins[0]].size(); i++) { const Ap& a = aps_[pins[0]][i]; push(a.l, a.t, a.c, apCost(s, a), 0); }
    else {
      // Far away parts of the tree only matter when everything close is blocked.
      float mh = 1e30f;
      hv.resize(tree.size());
      for (size_t i = 0; i < tree.size(); i++) { const Node& q = tree[i]; hv[i] = h(q.l, G_[q.l].at(q.t, q.c)); mh = std::min(mh, hv[i]); }
      float lim = full ? 1e30f : 1.5f * mh + 8 * viaCost_;
      for (size_t i = 0; i < tree.size(); i++) if (hv[i] <= lim) push(tree[i].l, tree[i].t, tree[i].c, 0, 0);
    }
    int hit = -1, turns = 0;
    float half = 0.5f * unit_;
    SearchQueue::Entry e;
    while (s.queue.pop(e)) {
      if (e.l < 0) {
        hit = e.t;
        if (tg[hit].pin == aim || turns == 2) break;
        // Another pin is closer than the one aimed at. Aim there, as this may not be its best entry.
        turns++;
        aimAt(tg[hit].pin);
        s.queue.push(e.g, e.g, -1, -1, hit, 0);
        s.queue.rekey([&](const SearchQueue::Entry& q) { return q.l < 0 ? q.g : q.g + h(q.l, G_[q.l].at(q.t, q.c)); });
        hit = -1;
        continue;
      }
      int k = e.k;
      if (e.g > s.g[k]) continue;
      s.pops++;
      for (int a = s.apAt[k]; a >= 0; a = tg[a].next) if (!done[tg[a].pin]) {
        float g = e.g + apCost(s, *tg[a].a);
        s.queue.push(g, g, -1, -1, a, 0);
      }
      const GL& g = G_[e.l];
      size_t q = g.id(e.t, e.c);
      uint8_t from = s.from[k];
      const float fac = facAt(s, e.l, e.t, e.c);
      auto wire = [&](size_t w, int c2, uint8_t dir) {
        float len = (float)std::abs(g.C[c2] - g.C[e.c]);
        int k2;
        float f2 = fac;
        if (g.cg[c2] == g.cg[e.c]) k2 = k + (c2 - e.c);
        else {
          if (hasFence && (g.H ? fenced(e.l, g.cg[e.c], g.tg[e.t], g.cg[c2], g.tg[e.t]) : fenced(e.l, g.tg[e.t], g.cg[e.c], g.tg[e.t], g.cg[c2]))) return;
          k2 = loc(s, e.l, e.t, c2);
          if (k2 < 0) return;
          f2 = facAt(s, e.l, e.t, c2);
        }
        float cost = len * f2;
        const uint8_t* x = C_[w].w;
        if (any(x)) {
          if (x[kFixed]) { if (!allowHard) return; cost += 20.f * (len + half); }
          if (x[kRouted]) cost += conf_ * (len + half);
          cost += hist_ * x[kHistory] * (len + half) * 0.5f + resv_ * x[kReserved];
        }
        pushAt(k2, e.l, e.t, c2, e.g + cost, dir);
      };
      if (e.c + 1 < g.nc && from != 2) wire(q, e.c + 1, 1);
      if (e.c > 0 && from != 1) wire(q - 1, e.c - 1, 2);
      auto jog = [&](size_t j, int t2, uint8_t dir) {
        if (hasFence && g.tg[t2] != g.tg[e.t] && (g.H ? fenced(e.l, g.cg[e.c], g.tg[e.t], g.cg[e.c], g.tg[t2]) : fenced(e.l, g.tg[e.t], g.cg[e.c], g.tg[t2], g.cg[e.c]))) return;
        float len = (float)std::abs(g.T[t2] - g.T[e.t]);
        float cost = len * kJog * fac;
        const uint8_t* x = C_[j].j;
        if (any(x)) {
          if (x[kFixed]) { if (!allowHard) return; cost += 20.f * (len + half); }
          cost += conf_ * (len + half) * std::min<int>(x[kRouted], 3) + resv_ * x[kReserved];
        }
        int n = std::max(C_[q].v[kHistory], C_[g.id(t2, e.c)].v[kHistory]);
        if (n) cost += hist_ * n * (len + half) * 0.5f;
        push(e.l, t2, e.c, e.g + cost, dir);
      };
      if (e.l <= jogMax_) {
        if (e.t + 1 < g.nt && from != 6) jog(q, e.t + 1, 5);
        if (e.t > 0 && from != 5) jog(q - g.nc, e.t - 1, 6);
      }
      auto via = [&](size_t v, int l2, int t2, int c2, uint8_t dir) {
        float cost = viaCost_;
        // The path may have come through the same cut layer a short distance ago.
        int near = cutPitch_[std::min(e.l, l2)];
        Point here = g.at(e.t, e.c);
        Node z{e.l, e.t, e.c};
        for (uint8_t f = from; f == 1 || f == 2 || f == 5 || f == 6;) {
          if (f == 1) z.c--; else if (f == 2) z.c++; else if (f == 5) z.t--; else z.t++;
          Point p = g.at(z.t, z.c);
          if (std::abs(p.x - here.x) >= near || std::abs(p.y - here.y) >= near) break;
          f = s.from[loc(s, z.l, z.t, z.c)];
          if (f == (dir == 3 ? 4 : 3)) { cost += 6.f * conf_ * unit_; break; }
        }
        const uint8_t* x = C_[v].v;
        if (x[kFixed]) { if (!allowHard) return; cost += 50.f * unit_; }
        int k2 = loc(s, l2, t2, c2);
        if (k2 < 0) return;
        if (int n = x[kRouted] + s.own[dir == 3 ? k2 : k]) cost += conf_ * 1.5f * unit_ * std::min(n, 4);
        if (any(x)) cost += hist_ * x[kHistory] * unit_ + resv_ * x[kReserved];
        pushAt(k2, l2, t2, c2, e.g + cost, dir);
      };
      if (e.l < hi_ && g.up[e.c] >= 0 && g.t2up[e.t] >= 0 && from != 4) via(G_[e.l + 1].id(g.up[e.c], g.t2up[e.t]), e.l + 1, g.up[e.c], g.t2up[e.t], 3);
      if (e.l > lo_ && g.dn[e.c] >= 0 && g.t2dn[e.t] >= 0 && from != 3) via(q, e.l - 1, g.dn[e.c], g.t2dn[e.t], 4);
    }
    if (hit < 0) {
      if (!first && !full) { full = true; continue; }
      ok = false;
      break;
    }
    full = false;
    const Ap& a = *tg[hit].a;
    std::vector<Node> path;
    Node x{a.l, a.t, a.c};
    for (;;) {
      path.push_back(x);
      uint8_t f = s.from[loc(s, x.l, x.t, x.c)];
      if (f == 0) break;
      const GL& g = G_[x.l];
      if (f == 1) x.c--;
      else if (f == 2) x.c++;
      else if (f == 5) x.t--;
      else if (f == 6) x.t++;
      else if (f == 3) x = Node{x.l - 1, g.dn[x.c], g.t2dn[x.t]};
      else x = Node{x.l + 1, g.up[x.c], g.t2up[x.t]};
    }
    if (first) {
      // The cheapest access point at the node where the path left the first pin.
      const Ap* b = nullptr;
      for (auto& q : aps_[pins[0]]) if (q.l == x.l && q.t == x.t && q.c == x.c && (!b || apCost(s, q) < apCost(s, *b))) b = &q;
      used.push_back(*b);
      if (b->via >= 0) ownCuts.emplace_back(T_.layers[T_.vias[b->via].bot].level, T_.vias[b->via].cutBox.shift(b->p.x, b->p.y));
    }
    used.push_back(a);
    size_t oc = first ? 0 : ownCuts.size();
    if (a.via >= 0) ownCuts.emplace_back(T_.layers[T_.vias[a.via].bot].level, T_.vias[a.via].cutBox.shift(a.p.x, a.p.y));
    for (size_t i = 0; i + 1 < path.size(); i++) if (path[i].l != path[i + 1].l) {
      int l = std::min(path[i].l, path[i + 1].l);
      Point p = G_[path[i].l].at(path[i].t, path[i].c);
      ownCuts.emplace_back(l, T_.vias[dv_[l]].cutBox.shift(p.x, p.y));
    }
    for (size_t i = oc; i < ownCuts.size(); i++) ownCut(s, ownCuts[i].first, ownCuts[i].second);
    // The last node is already part of the tree unless this is the first path.
    for (size_t i = 0; i < path.size() - (first ? 0 : 1); i++) {
      tree.push_back(path[i]);
      Point p = G_[path[i].l].at(path[i].t, path[i].c);
      for (size_t k = 1; k < pins.size(); k++) if (!done[k]) dist[k] = std::min(dist[k], manhattan(p, tbox[k].center()));
    }
    paths.push_back(std::move(path));
    done[tg[hit].pin] = 1;
    left--;
  }
  for (int k : s.ownAt) s.own[k] = 0;
  s.ownAt.clear();
  s.ownAp.clear();
  for (int k : marked) s.apAt[k] = -1;
  if (!ok && !allowHard) return false;
  finishNet(n, paths, used);
  N.routed = ok;
  return ok;
}

void DRouter::finishNet(int n, const std::vector<std::vector<Node>>& paths, const std::vector<Ap>& used) {
  Net& N = db_.nets[n];
  N.wires.clear();
  N.vias.clear();
  N.patches.clear();
  std::map<std::pair<int, int>, std::vector<std::pair<int, int>>> runs;  // (level, track) -> coordinate intervals
  std::map<std::pair<int, int>, std::vector<std::pair<int, int>>> jogs;  // (level, crossing) -> track intervals
  std::set<std::array<int, 3>> vias;
  for (auto& p : paths)
    for (size_t i = 0; i + 1 < p.size(); i++) {
      const Node &a = p[i], &b = p[i + 1];
      if (a.l == b.l && a.t != b.t) jogs[{a.l, a.c}].emplace_back(std::min(a.t, b.t), std::max(a.t, b.t));
      else if (a.l == b.l) runs[{a.l, a.t}].emplace_back(std::min(G_[a.l].C[a.c], G_[a.l].C[b.c]), std::max(G_[a.l].C[a.c], G_[a.l].C[b.c]));
      else { Point q = G_[a.l].at(a.t, a.c); int l = std::min(a.l, b.l); if (vias.insert({l, q.x, q.y}).second) N.vias.push_back({dv_[l], q}); }
    }
  for (auto& a : used) {
    if (a.via >= 0) N.vias.push_back({a.via, a.p});
    const GL& g = G_[a.l];
    int al = g.H ? a.p.x : a.p.y, ac = g.H ? a.p.y : a.p.x;
    if (al != g.C[a.c]) runs[{a.l, a.t}].emplace_back(std::min(al, g.C[a.c]), std::max(al, g.C[a.c]));
    if (ac != g.T[a.t]) {
      Wire w;
      w.layer = g.layer;
      w.width = g.w;
      w.a = a.p;
      w.b = g.H ? Point(al, g.T[a.t]) : Point(g.T[a.t], al);
      N.wires.push_back(w);
    }
  }
  for (auto& kv : runs) {
    auto& v = kv.second;
    std::sort(v.begin(), v.end());
    const GL& g = G_[kv.first.first];
    int t = g.T[kv.first.second];
    for (size_t i = 0; i < v.size();) {
      int a = v[i].first, b = v[i].second;
      size_t j = i + 1;
      while (j < v.size() && v[j].first <= b) { b = std::max(b, v[j].second); j++; }
      Wire w;
      w.layer = g.layer;
      w.width = g.w;
      w.a = g.H ? Point(a, t) : Point(t, a);
      w.b = g.H ? Point(b, t) : Point(t, b);
      N.wires.push_back(w);
      i = j;
    }
  }
  for (auto& kv : jogs) {
    auto& v = kv.second;
    std::sort(v.begin(), v.end());
    const GL& g = G_[kv.first.first];
    for (size_t i = 0; i < v.size();) {
      int a = v[i].first, b = v[i].second;
      size_t j = i + 1;
      while (j < v.size() && v[j].first <= b) { b = std::max(b, v[j].second); j++; }
      Wire w;
      w.layer = g.layer;
      w.width = g.w;
      w.a = g.at(a, kv.first.second);
      w.b = g.at(b, kv.first.second);
      N.wires.push_back(w);
      i = j;
    }
  }
  repairNet(n);
}

// Conflicts of a patch with other nets. The counters answer most calls; they know only whole pieces
// between crossings, so what they object to is looked at shape by shape.
int DRouter::conflictsOf(int net, int l, const Rect& r) const {
  const GL& g = G_[l];
  int plo = g.H ? r.ly : r.lx, phi = g.H ? r.hy : r.hx, alo = g.H ? r.lx : r.ly, ahi = g.H ? r.hx : r.hy;
  int t = (int)(std::lower_bound(g.T.begin(), g.T.end(), (plo + phi) / 2) - g.T.begin());
  if (t >= g.nt || (t > 0 && (plo + phi) / 2 - g.T[t - 1] < g.T[t] - (plo + phi) / 2)) t--;
  int c0 = (int)(std::upper_bound(g.C.begin(), g.C.end(), alo + g.hw) - g.C.begin()) - 1, c1 = (int)(std::lower_bound(g.C.begin(), g.C.end(), ahi - g.hw) - g.C.begin());
  if (c0 < 0 || c1 >= g.nc) return 1000;
  int hard = 0, soft = 0;
  size_t q = g.id(t, 0);
  for (int c = c0; c < c1; c++) { hard += C_[q + c].w[kFixed]; soft += C_[q + c].w[kRouted]; }
  if (!hard && !soft) return 0;
  const Layer& L = T_.rl(l);
  int s = hard && fixedClash(L.idx, r, net) ? 100 : 0;
  if (!soft) return s;
  std::vector<int> cells, seen;
  std::vector<std::pair<int, Rect>> m;
  Rect box;
  addCells(l, r.bloat(L.maxSpacing()), cells);
  for (int k : cells) for (int o : at_[k]) {
    if (o == net || std::find(seen.begin(), seen.end(), o) != seen.end()) continue;
    seen.push_back(o);
    netShapes(o, m, box);
    for (auto& x : m) if (x.first == L.idx && viaClash(r, x.second, L, x.second.minDim())) s++;
  }
  return s;
}

// Repairs what single tracks cannot see: slots and necks between shapes of the net, small holes
// and small islands of metal.
void DRouter::repairNet(int n) {
  Net& N = db_.nets[n];
  std::vector<std::vector<Rect>> sh(hi_ + 1), pin(hi_ + 1);
  for (auto& w : N.wires) sh[T_.layers[w.layer].level].push_back(w.rect());
  for (auto& v : N.vias) {
    const ViaDef& D = T_.vias[v.via];
    int l = T_.layers[D.bot].level;
    if (l >= lo_) sh[l].push_back(D.botBox.shift(v.p.x, v.p.y));
    if (l + 1 <= hi_) sh[l + 1].push_back(D.topBox.shift(v.p.x, v.p.y));
  }
  std::vector<LShape> ps;
  for (int p : N.pins) db_.pinShapes(p, ps);
  for (auto& q : ps) if (T_.layers[q.layer].isRouting() && T_.layers[q.layer].level >= lo_ && T_.layers[q.layer].level <= hi_) pin[T_.layers[q.layer].level].push_back(q.r);
  const int grid = std::max(1, T_.mfgGrid);
  for (int l = lo_; l <= hi_; l++) {
    // v holds the routes first and then the pins of the net on this layer.
    std::vector<Rect> &v = sh[l], &P = pin[l];
    if (v.empty()) continue;
    const Layer& L = T_.rl(l);
    const int mw = L.minWidth > 0 ? L.minWidth : L.width;
    auto patch = [&](const Rect& r) { N.patches.push_back({T_.routing[l], r}); v.push_back(r); };
    auto ours = [&](const Rect& q) { for (auto& r : v) if (r.touches(q) && (P.empty() || !coveredBy(r, P))) return true; return false; };
    fillNotches(l, v, P, patch);
    for (int pass = 0; pass < 4; pass++) {
      size_t m = v.size();
      std::vector<Rect> u = v, nk;
      u.insert(u.end(), P.begin(), P.end());
      findNecks(u, mw, nk);
      for (auto& q : nk) {
        if (!ours(q)) continue;
        // A block over the neck, long enough along the track to keep its own corners apart.
        int e = mw - (L.horizontal ? q.w() : q.h()), f = std::max(0, mw - (L.horizontal ? q.h() : q.w()) + 1) / 2;
        Rect b = L.horizontal ? q.bloat(e, f) : q.bloat(f, e);
        patch(Rect(b.lx / grid * grid, b.ly / grid * grid, (b.hx + grid - 1) / grid * grid, (b.hy + grid - 1) / grid * grid));
      }
      if (L.minEnclosedArea > 0) {
        std::vector<std::vector<Rect>> hs;
        findHoles(u, L.minEnclosedArea, hs);
        for (auto& h : hs) {
          Rect q = Rect::empty();
          bool o = false;
          for (auto& r : h) { q.merge(r); o |= ours(r); }
          if (!o) continue;
          // At least a full width in both directions, so the patch overlaps the metal around it.
          int e = std::max(0, mw - q.w() + 1) / 2, f = std::max(0, mw - q.h() + 1) / 2;
          q = q.bloat(e, f);
          patch(Rect(q.lx / grid * grid, q.ly / grid * grid, (q.hx + grid - 1) / grid * grid, (q.hy + grid - 1) / grid * grid));
        }
      }
      if (v.size() == m) break;
      fillNotches(l, v, P, patch);
    }
    if (L.minArea > 0) fixArea(n, l, v, P, patch);
  }
}

// Extends metal that is smaller than the minimum area along its track.
template <class F>
void DRouter::fixArea(int net, int l, std::vector<Rect>& v, const std::vector<Rect>& pins, F&& patch) const {
  int64_t need = T_.rl(l).minArea;
  std::vector<int> uf(v.size());
  for (size_t i = 0; i < v.size(); i++) uf[i] = (int)i;
  auto find = [&](int x) { while (uf[x] != x) x = uf[x] = uf[uf[x]]; return x; };
  for (size_t i = 0; i < v.size(); i++) for (size_t j = i + 1; j < v.size(); j++) if (v[i].touches(v[j])) uf[find((int)i)] = find((int)j);
  const size_t m = uf.size();
  for (size_t i = 0; i < m; i++) {
    if (find((int)i) != (int)i) continue;
    std::vector<Rect> rs;
    Rect box = Rect::empty();
    for (size_t j = 0; j < m; j++) if (find((int)j) == (int)i) { rs.push_back(v[j]); box.merge(v[j]); }
    int64_t area = unionArea(rs);
    if (area >= need) continue;
    // Pins on the same layer add their own area.
    bool onPin = false;
    for (auto& q : pins) if (q.touches(box) && q.area() + area >= need) onPin = true;
    if (onPin) continue;
    const GL& g = G_[l];
    int grid = std::max(1, T_.mfgGrid);
    int64_t miss = need - area;
    int ext = (int)((miss + g.w - 1) / g.w);
    ext = (ext + grid - 1) / grid * grid;
    // The patch continues the track of the largest piece.
    Rect big = rs[0];
    for (auto& r : rs) if (r.area() > big.area()) big = r;
    int mid = g.H ? (big.ly + big.hy) / 2 : (big.lx + big.hx) / 2;
    int a = g.H ? box.lx : box.ly, b = g.H ? box.hx : box.hy;
    Rect best;
    int bs = INT32_MAX;
    for (int k : {0, 8, 4, 2, 6, 1, 7, 3, 5}) {
      int left = (int)((int64_t)ext * k / 8) / grid * grid, right = ext - left;
      Rect r = g.H ? Rect(a - left, mid - g.hw, b + right, mid + g.hw) : Rect(mid - g.hw, a - left, mid + g.hw, b + right);
      int c = db_.die.contains(r) ? conflictsOf(net, l, r) : 100000;
      if (c < bs) { bs = c; best = r; }
      if (c == 0) break;
    }
    patch(best);
  }
}

// Closes slots between shapes of the same net that are narrower than the spacing rule.
template <class F>
void DRouter::fillNotches(int l, std::vector<Rect>& v, const std::vector<Rect>& pins, F&& patch) const {
  const int sp = G_[l].sp, w = G_[l].w;
  std::vector<std::pair<Rect, bool>> s;
  for (auto& r : v) s.emplace_back(r, true);
  for (auto& r : pins) s.emplace_back(r, false);
  std::sort(s.begin(), s.end());
  // How far a patch reaches into a shape: a full width, or all of a narrow shape.
  auto reach = [&](int d) { return d < 2 * w ? d : w; };
  size_t m = s.size();
  for (size_t i = 0; i < m; i++)
    for (size_t j = i + 1; j < m && s[j].first.lx < s[i].first.hx + sp; j++) {
      if (!s[i].second && !s[j].second) continue;
      const Rect a = s[i].first, b = s[j].first;
      int dx = gapX(a, b), dy = gapY(a, b);
      if ((dx == 0 && dy == 0) || (int64_t)dx * dx + (int64_t)dy * dy >= (int64_t)sp * sp) continue;
      Rect g(std::min(a.hx, b.hx), std::min(a.hy, b.hy), std::max(a.lx, b.lx), std::max(a.ly, b.ly));
      if (dy == 0) std::swap(g.ly, g.hy);
      if (dx == 0) std::swap(g.lx, g.hx);
      std::vector<Rect> c;
      for (auto& q : v) if (q.touches(g)) c.push_back(q);
      for (auto& q : pins) if (q.touches(g)) c.push_back(q);
      if (coveredBy(g, c)) continue;
      if (!s[i].second || !s[j].second) {
        // Routes that a pin covers change nothing.
        const Rect& r = s[i].second ? a : b;
        if (coveredBy(r, pins)) continue;
      }
      if (dy == 0) {
        const Rect &L = a.hx <= b.lx ? a : b, &R = a.hx <= b.lx ? b : a;
        g.lx = L.hx - reach(L.w()); g.hx = R.lx + reach(R.w());
        // A very thin overlap would leave a sliver.
        if (g.h() < w) { g.ly = std::max(std::min(a.ly, b.ly), g.ly - (w - g.h())); g.hy = std::max(g.hy, g.ly + w); }
      } else if (dx == 0) {
        const Rect &L = a.hy <= b.ly ? a : b, &R = a.hy <= b.ly ? b : a;
        g.ly = L.hy - reach(L.h()); g.hy = R.ly + reach(R.h());
        if (g.w() < w) { g.lx = std::max(std::min(a.lx, b.lx), g.lx - (w - g.w())); g.hx = std::max(g.hx, g.lx + w); }
      } else g = g.bloat(w);  // corner to corner: a block that overlaps both
      patch(g);
    }
}

void DRouter::addHistory(const DrcViolation& v) {
  const Layer& L = T_.layers[v.layer];
  auto bump = [](uint8_t& x) { if (x < 250) x++; };
  auto range = [](const std::vector<int>& a, int lo, int hi, int& i0, int& i1) {
    i0 = (int)(std::lower_bound(a.begin(), a.end(), lo) - a.begin());
    i1 = (int)(std::upper_bound(a.begin(), a.end(), hi) - a.begin());
  };
  auto vias = [&](int ul, const Rect& r) {
    if (ul < lo_ || ul > hi_) return;
    const GL& g = G_[ul];
    int t0, t1, c0, c1;
    range(g.T, g.H ? r.ly : r.lx, g.H ? r.hy : r.hx, t0, t1);
    range(g.C, g.H ? r.lx : r.ly, g.H ? r.hx : r.hy, c0, c1);
    for (int t = t0; t < t1; t++) for (int c = c0; c < c1; c++) bump(C_[g.id(t, c)].v[kHistory]);
  };
  if (L.isRouting()) {
    int l = L.level;
    if (l >= lo_ && l <= hi_) {
      const GL& g = G_[l];
      Rect r = v.r.bloat(g.hw + g.sp / 2);
      int t0, t1, c0, c1;
      range(g.T, g.H ? r.ly : r.lx, g.H ? r.hy : r.hx, t0, t1);
      range(g.C, g.H ? r.lx : r.ly, g.H ? r.hx : r.hy, c0, c1);
      c0 = std::max(0, c0 - 1);
      c1 = std::min(g.nc - 1, c1);
      for (int t = t0; t < t1; t++) for (int c = c0; c < c1; c++) bump(C_[g.id(t, c)].w[kHistory]);
    }
    apS_.idx[v.layer].query(v.r.bloat(1), [&](int i) { bump(ap_[kHistory][apS_.s[v.layer][i].obj]); });
    int m = L.width + L.spacing;
    vias(l, v.r.bloat(m));
    vias(l + 1, v.r.bloat(m));
  } else if (L.isCut()) {
    vias(L.level + 1, v.r.bloat(L.width));
    apS_.idx[v.layer].query(v.r.bloat(1), [&](int i) { bump(ap_[kHistory][apS_.s[v.layer][i].obj]); });
  }
}

void DRouter::addCells(int l, const Rect& r, std::vector<int>& cells) const {
  int x0 = std::max(0, (r.lx - db_.die.lx) / tile_), x1 = std::min(ntx_ - 1, (r.hx - 1 - db_.die.lx) / tile_);
  int y0 = std::max(0, (r.ly - db_.die.ly) / tile_), y1 = std::min(nty_ - 1, (r.hy - 1 - db_.die.ly) / tile_);
  for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) cells.push_back((l * nty_ + y) * ntx_ + x);
}

// Tiles of a net per layer: guide, pins and the old route.
void DRouter::netCells(int n, std::vector<int>& cells) const {
  cells.clear();
  const Net& N = db_.nets[n];
  for (auto& g : N.guides) addCells(T_.layers[g.layer].level, g.r, cells);
  for (int p : N.pins) for (auto& a : aps_[p]) { Point q = G_[a.l].at(a.t, a.c); addCells(a.l, Rect(q.x, q.y, q.x + 1, q.y + 1), cells); }
  for (auto& w : N.wires) addCells(T_.layers[w.layer].level, w.rect(), cells);
  std::sort(cells.begin(), cells.end());
  cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
}

void DRouter::netShapes(int n, std::vector<std::pair<int, Rect>>& s, Rect& box) const {
  const Net& N = db_.nets[n];
  s.clear();
  for (auto& w : N.wires) s.emplace_back(w.layer, w.rect());
  for (auto& p : N.patches) s.emplace_back(p.layer, p.r);
  for (auto& v : N.vias) {
    const ViaDef& D = T_.vias[v.via];
    s.emplace_back(D.bot, D.botBox.shift(v.p.x, v.p.y));
    s.emplace_back(D.top, D.topBox.shift(v.p.x, v.p.y));
    for (auto& c : D.cutR) s.emplace_back(D.cut, c.shift(v.p.x, v.p.y));
  }
  box = Rect::empty();
  for (auto& q : s) box.merge(q.second);
}

bool DRouter::shapesClash(const std::vector<std::pair<int, Rect>>& a, const std::vector<std::pair<int, Rect>>& b, const Rect& boxB) const {
  for (auto& p : a) {
    const Layer& L = T_.layers[p.first];
    const int m = L.isCut() ? L.spacing : L.maxSpacing();
    if (!p.second.bloat(m).overlaps(boxB)) continue;
    for (auto& q : b) if (q.first == p.first) {
      if (L.isCut()) { double dx = gapX(p.second, q.second), dy = gapY(p.second, q.second); if (dx * dx + dy * dy < (double)m * m) return true; }
      else if (viaClash(p.second, q.second, L, q.second.minDim())) return true;
    }
  }
  return false;
}

// Routes the nets in rounds. The nets of one round do not see each other, so they can run at the same
// time and the result does not depend on the number of threads. A net that ran into another one of its
// round goes first in the next round. Nets that share a tile of a layer are kept in different rounds.
void DRouter::routeBatch(const std::vector<int>& nets, int grow, std::vector<Scratch>& scr) {
  const size_t kRound = 24, kLook = 512;
  std::vector<std::vector<int>> cells(nets.size());
  parallelDynamic((int)nets.size(), [&](int i, int) { netCells(nets[i], cells[i]); }, 64);
  std::vector<int> busy((size_t)(hi_ + 1) * ntx_ * nty_, -1), rest(nets.size()), later, now, failed;
  std::iota(rest.begin(), rest.end(), 0);
  std::vector<char> ok;
  struct Done { std::vector<std::pair<int, Rect>> s; Rect box; };
  std::vector<Done> done(kRound);
  auto stampOwn = [&](int n, int sign) { reserve(n, sign); stampPins(n, sign); };
  for (int round = 0; !rest.empty(); round++) {
    now.clear();
    later.clear();
    size_t q = 0;
    for (; q < rest.size() && q < kLook && now.size() < kRound; q++) {
      const auto& c = cells[rest[q]];
      if (std::any_of(c.begin(), c.end(), [&](int k) { return busy[k] == round; })) { later.push_back(rest[q]); continue; }
      for (int k : c) busy[k] = round;
      now.push_back(rest[q]);
    }
    later.insert(later.end(), rest.begin() + q, rest.end());
    for (int i : now) {
      int n = nets[i];
      stampNet(n, -1);
      Net& N = db_.nets[n];
      N.wires.clear();
      N.vias.clear();
      N.patches.clear();
      stampOwn(n, -1);
    }
    ok.assign(now.size(), 0);
    parallelDynamic((int)now.size(), [&](int i, int th) { ok[i] = routeNet(nets[now[i]], scr[th], grow, false); });
    rest.clear();
    size_t k = 0;
    for (size_t i = 0; i < now.size(); i++) {
      int n = nets[now[i]];
      stampOwn(n, 1);
      if (!ok[i]) { failed.push_back(n); continue; }
      Done& d = done[k];
      netShapes(n, d.s, d.box);
      bool clash = false;
      for (size_t j = 0; j < k && !clash; j++) clash = shapesClash(d.s, done[j].s, done[j].box);
      if (clash) {
        Net& N = db_.nets[n];
        N.wires.clear();
        N.vias.clear();
        N.patches.clear();
        rest.push_back(now[i]);
      } else {
        stampNet(n, 1);
        k++;
      }
    }
    rest.insert(rest.end(), later.begin(), later.end());
  }
  // Nets without a way inside their area get more room, one after the other.
  for (int n : failed) {
    stampOwn(n, -1);
    if (!routeNet(n, scr[0], grow + 1, false) && !routeNet(n, scr[0], grow + 3, false)) { routeNet(n, scr[0], grow + 4, true); fails_[n]++; }
    stampOwn(n, 1);
    stampNet(n, 1);
  }
}

// A net that came with routes but without a global route may move around in the area of its old wires.
void guidesFromRoutes(Db& db, int net) {
  Net& N = db.nets[net];
  if (!N.guides.empty() && !N.guidesPartial) return;
  const int e = db.rowHeight();
  for (auto& w : N.wires) N.guides.push_back({w.layer, w.rect().bloat(e)});
  for (auto& v : N.vias) {
    const ViaDef& d = db.tech.vias[v.via];
    for (int l : {d.bot, d.top}) N.guides.push_back({l, Rect(v.p.x, v.p.y, v.p.x, v.p.y).bloat(e)});
  }
  N.guidesPartial = false;
}

// Pins that came or moved after global routing get room along a Steiner tree.
void guidesForPins(Db& db, int net, int lo, int hi) {
  Net& N = db.nets[net];
  std::vector<Point> at;
  bool inside = true;
  for (int p : N.pins) {
    at.push_back(db.pinLoc(p));
    inside &= std::any_of(N.guides.begin(), N.guides.end(), [&](const Guide& g) { return g.r.contains(at.back()); });
  }
  if (inside) return;
  SteinerTree s = steinerTree(at);
  for (size_t v = 0; v < s.pts.size(); v++) {
    if (s.parent[v] < 0) continue;
    Rect r = Rect::empty();
    r.merge(s.pts[v]);
    r.merge(s.pts[s.parent[v]]);
    r = r.bloat(db.rowHeight());
    for (int l = lo; l <= hi; l++) N.guides.push_back({db.tech.routing[l], r});
  }
}

DrtResult DRouter::run() {
  Timer tm;
  DrtResult res;
  makeGrid();
  chooseVias();
  size_t nn = db_.nets.size();
  want_.assign(nn, 0);
  fails_.assign(nn, 0);
  const bool eco = !opt_.nets.empty();
  std::vector<int> list, cur;
  auto routable = [&](int n) { const Net& N = db_.nets[n]; return !N.dead && !isPG(N.use) && !N.special && N.pins.size() >= 2; };
  if (!eco) {
    for (size_t n = 0; n < nn; n++) if (routable((int)n)) { want_[n] = 1; list.push_back((int)n); db_.nets[n].wires.clear(); db_.nets[n].vias.clear(); db_.nets[n].patches.clear(); db_.nets[n].routed = false; }
  } else {
    // The other routes stay where they are until they are in the way.
    for (int n : opt_.nets) if (routable(n) && !want_[n]) { want_[n] = 1; list.push_back(n); }
    for (size_t n = 0; n < nn; n++) if (!want_[n] && routable((int)n) && !db_.nets[n].wires.empty()) { want_[n] = 1; list.push_back((int)n); }
    for (int n : list) guidesFromRoutes(db_, n);
    for (int n : opt_.nets) if (want_[n]) {
      const bool clk = db_.nets[n].use == Use::CLOCK && opt_.clkMinLevel > 0;
      guidesForPins(db_, n, clk ? opt_.clkMinLevel : lo_, clk ? hi_ : std::max(lo_ + 1, opt_.maxLevel > 0 ? std::min(hi_, opt_.maxLevel) : hi_));
    }
  }
  int noGuide = 0;
  for (int n : list) if (db_.nets[n].guides.empty()) noGuide++;
  if (noGuide) fail("DRT", 6, "%d nets have no global route, run global_route first", noGuide);
  collectFixed(db_, fixed_);
  for (size_t li = 0; li < T_.layers.size(); li++) {
    const Layer& L = T_.layers[li];
    if (L.isRouting() && L.level >= lo_) for (auto& q : fixed_.s[li]) stampTo(L.level, q.r, kFixed, 1, q.ruleWidth());
    if (L.isCut()) for (auto& q : fixed_.s[li]) stampCut(L.level, q.r, true, 1);
  }
  closeBorder();
  makeAccess();
  if (eco) {
    std::vector<int> all;
    for (size_t n = 0; n < nn; n++) if (!db_.nets[n].dead) all.push_back((int)n);
    stampAll(all);
  }
  resv_ = kReserve * viaCost_;
  shared_ = true;
  parallelDynamic((int)list.size(), [&](int i, int) { reserve(list[i], 1); }, 16);
  shared_ = false;
  if (opt_.verbose) info("DRT", 7, "routing %d nets with %d threads", (int)(eco ? opt_.nets.size() : list.size()), threadCount());
  std::vector<Scratch> scr(threadCount() + 1);
  std::sort(list.begin(), list.end(), [&](int a, int b) { int64_t x = db_.hpwl(a), y = db_.hpwl(b); return x != y ? x < y : a < b; });
  cur = list;
  if (eco) { std::set<int> given(opt_.nets.begin(), opt_.nets.end()); cur.erase(std::remove_if(cur.begin(), cur.end(), [&](int n) { return !given.count(n); }), cur.end()); }
  std::vector<DrcViolation> vio;
  int best = INT32_MAX, stall = 0, backs = 0;
  // Routes of the best round, for the nets that changed since then.
  struct Saved { int n; std::vector<Wire> w; std::vector<WVia> v; std::vector<Patch> p; bool ok; };
  std::vector<Saved> saved;
  std::vector<char> isSaved(nn, 0);
  std::vector<DrcViolation> bestVio;
  int age = 0;  // rounds since the prices started to grow
  for (int it = 0; it < std::max(1, opt_.iterations); it++, age++) {
    conf_ = it == 0 && !eco ? kConfFirst : kConfRepair * std::min(10.f, std::pow(kConfGrowth, (float)age));
    hist_ = age == 0 ? 0.f : kPast * (1 + kPastGrowth * age);
    Timer t1;
    for (int n : cur) if (it > 0 && !isSaved[n]) { const Net& N = db_.nets[n]; isSaved[n] = 1; saved.push_back({n, N.wires, N.vias, N.patches, N.routed}); }
    routeBatch(cur, kGrow, scr);
    double tr = t1.sec();
    LayerShapes rs;
    collectRoutes(db_, rs);
    // Every net with a violation was rerouted, so only pairs with a rerouted net can be bad.
    vio.clear();
    if (it == 0) checkDrc(db_, fixed_, rs, vio);
    else { std::vector<char> sel(nn, 0); for (int n : cur) sel[n] = 1; checkDrc(db_, fixed_, rs, vio, &sel); }
    int fl = 0;
    for (int n : list) fl += !db_.nets[n].routed;
    if (opt_.verbose) {
      int k[8] = {0};
      for (auto& v : vio) k[v.kind]++;
      int64_t pops = 0;
      for (auto& s : scr) { pops += s.pops; s.pops = 0; }
      out("  iteration %2d: %6d nets, %6d violations (short %d, spacing %d, cut %d, other %d), %d unrouted, %.1fs (check %.1fs, %.1f M nodes)", it, (int)cur.size(), (int)vio.size(), k[0], k[1], k[3], (int)vio.size() - k[0] - k[1] - k[3], fl, tm.sec(), t1.sec() - tr, pops * 1e-6);
    }
    res.iterations = it + 1;
    if ((int)vio.size() + 1000 * fl < best) {
      best = (int)vio.size() + 1000 * fl;
      stall = backs = 0;
      for (auto& q : saved) isSaved[q.n] = 0;
      saved.clear();
      bestVio = vio;
    } else if (++stall > kStallBack) {
      if (++backs > kBacks) break;
      // The prices of the past push more and more nets around. Start again from the best routes, without prices
      // and with the bad nets alone.
      for (auto& q : saved) {
        Net& N = db_.nets[q.n];
        stampNet(q.n, -1);
        N.wires = q.w; N.vias = q.v; N.patches = q.p; N.routed = q.ok;
        stampNet(q.n, 1);
        isSaved[q.n] = 0;
      }
      saved.clear();
      vio = bestVio;
      collectRoutes(db_, rs);
      for (auto& c : C_) c.w[kHistory] = c.v[kHistory] = c.j[kHistory] = 0;
      std::fill(ap_[kHistory].begin(), ap_[kHistory].end(), 0);
      stall = 0;
      age = -1;
    }
    if (stall >= kStallJogs) jogMax_ = hi_;
    if (best == 0) break;
    if (it + 1 == opt_.iterations) break;
    for (auto& v : vio) addHistory(v);
    std::set<int> pick;
    for (auto& v : vio) {
      if (v.a >= 0 && want_[v.a]) pick.insert(v.a);
      if (v.b >= 0 && want_[v.b]) pick.insert(v.b);
    }
    for (int n : list) if (!db_.nets[n].routed) pick.insert(n);
    // Two nets that trade places need room from their neighbours.
    if (age >= 0 && ((stall > 0 && stall % 3 == 0) || (int)vio.size() < kFewViolations)) for (auto& v : vio) {
      const Layer& L = T_.layers[v.layer];
      for (int l = std::max(1, L.level - 1); l <= std::min(hi_, L.level + 1); l++) {
        int li = T_.routing[l];
        rs.idx[li].query(v.r.bloat(2 * unit_), [&](int i) { int n = rs.s[li][i].net; if (n >= 0 && want_[n]) pick.insert(n); });
      }
    }
    cur.assign(pick.begin(), pick.end());
    std::sort(cur.begin(), cur.end(), [&](int a, int b) { int64_t x = db_.hpwl(a), y = db_.hpwl(b); return x != y ? x < y : a < b; });
  }
  if (!saved.empty()) {
    for (auto& q : saved) { Net& N = db_.nets[q.n]; N.wires = q.w; N.vias = q.v; N.patches = q.p; N.routed = q.ok; }
    vio = bestVio;
  }
  res.violations = (int)vio.size();
  std::vector<int> open;
  res.open = checkConnectivity(db_, &open, opt_.verbose);
  for (int n : list) db_.nets[n].routeKey = db_.placeKey(n);
  for (auto& N : db_.nets) if (!N.dead) { for (auto& w : N.wires) res.wireUm += db_.toUm(manhattan(w.a, w.b)); res.vias += (int64_t)N.vias.size(); }
  res.seconds = tm.sec();
  db_.routeRev++;
  return res;
}

}  // namespace

std::vector<int> changedNets(const Db& db) {
  std::vector<int> r;
  for (size_t n = 0; n < db.nets.size(); n++) {
    const Net& N = db.nets[n];
    if (N.dead || isPG(N.use) || N.special || N.pins.size() < 2) continue;
    if (!N.routed || (N.wires.empty() && N.vias.empty()) || N.routeKey != db.placeKey((int)n)) r.push_back((int)n);
  }
  return r;
}

DrtResult detailedRoute(Db& db, const DrtOptions& o) {
  DrtResult res;
  { DRouter r(db, o); res = r.run(); }
  info("DRT", 10, "detailed route: %d violations, %d open nets, wire length %.1f um, %lld vias, %.1fs", res.violations, res.open, res.wireUm, (long long)res.vias, res.seconds);
  metric("drt_violations", res.violations);
  metric("drt_open_nets", res.open);
  metric("drt_wirelength_um", res.wireUm);
  metric("drt_vias", (double)res.vias);
  return res;
}

std::vector<DrcViolation> checkRoutes(const Db& db) {
  LayerShapes f, r;
  collectFixed(db, f);
  collectRoutes(db, r);
  std::vector<DrcViolation> v;
  checkDrc(db, f, r, v);
  return v;
}

void writeDrcReport(const Db& db, const std::vector<DrcViolation>& v, const std::string& file) {
  FILE* f = fopen(file.c_str(), "w");
  if (!f) fail("DRT", 11, "cannot write %s", file.c_str());
  auto nm = [&](int n) { return n < 0 ? std::string("obstruction") : db.nets[n].name; };
  for (auto& x : v) {
    fprintf(f, "violation type: %s\n  srcs: net:%s net:%s\n  bbox = (%.4f, %.4f) - (%.4f, %.4f) on Layer %s\n", drcKindName(x.kind), nm(x.a).c_str(), nm(x.b).c_str(), db.toUm(x.r.lx), db.toUm(x.r.ly), db.toUm(x.r.hx), db.toUm(x.r.hy), db.tech.layers[x.layer].name.c_str());
  }
  fclose(f);
}

}  // namespace hue

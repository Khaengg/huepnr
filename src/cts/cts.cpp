#include "cts/cts.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

#include "grt/steiner.h"
#include "util/log.h"

namespace hue {

static bool has(const std::string& s, const char* k) {
  std::string l;
  for (char c : s) l += (char)tolower((unsigned char)c);
  return l.find(k) != std::string::npos;
}

double ClockTree::Buf::delay(const Sta& sta, double load, double slewIn, double* slewOut) const {
  double d = 0, s = 0;
  for (int ai : lc->arcsTo[lc->bufOut]) {
    const LibArc& a = lc->arcs[ai];
    if (isCheckArc(a.type)) continue;
    for (int rf = 0; rf < 2; rf++) {
      if (a.delay[rf].empty()) continue;
      double x, y;
      sta.gateDelay(*lc, a, rf, slewIn, load, x, y);
      if (rf == RISE) d = std::max(d, x);
      s = std::max(s, y);
    }
  }
  if (slewOut) *slewOut = s;
  return d;
}

void ClockTree::prepare(const CtsOptions& o) {
  if (!sta_.hasLib()) fail("CTS", 1, "read a Liberty library first");
  if (!db_.hasPlacement()) fail("CTS", 2, "place the cells before building clock trees");
  sta_.update();
  bufs_.clear();
  std::vector<int> pick = o.buffers;
  if (o.rootBuffer >= 0 && !pick.empty()) pick.push_back(o.rootBuffer);
  if (pick.empty()) {
    std::vector<int> clk, any;
    for (size_t m = 0; m < db_.macros.size(); m++) {
      const LibCell* lc = sta_.cellOfMacro((int)m);
      if (!lc || !lc->isBuf || lc->dontUse || db_.macros[m].fromLiberty) continue;
      if (has(lc->name, "dly") || has(lc->name, "delay") || has(lc->name, "probe") || has(lc->name, "lpflow") || has(lc->name, "hold")) continue;
      (has(lc->name, "clk") || has(lc->name, "ck") ? clk : any).push_back((int)m);
    }
    // Clock buffers when there is a full range of them, otherwise every buffer.
    double rc = 1e30, ra = 1e30;
    for (int m : clk) rc = std::min(rc, sta_.cellOfMacro(m)->driveRes);
    for (int m : any) ra = std::min(ra, sta_.cellOfMacro(m)->driveRes);
    pick = clk;
    if (clk.size() < 4 || rc > 2.5 * ra) for (int m : any) if (clk.empty() || sta_.cellOfMacro(m)->driveRes < 0.9 * rc) pick.push_back(m);
  }
  std::sort(pick.begin(), pick.end());
  pick.erase(std::unique(pick.begin(), pick.end()), pick.end());
  for (int m : pick) {
    const LibCell* lc = sta_.cellOfMacro(m);
    if (!lc || !lc->isBuf) fail("CTS", 3, "%s is not a buffer", db_.macros[m].name.c_str());
    Buf b;
    b.macro = m;
    b.lc = lc;
    b.cin = std::max(lc->ports[lc->bufIn].cap[0], lc->ports[lc->bufIn].cap[1]);
    b.area = db_.toUm2((double)db_.macros[m].w * db_.macros[m].h);
    bufs_.push_back(b);
  }
  if (bufs_.empty()) fail("CTS", 4, "the library has no usable clock buffer");
  std::sort(bufs_.begin(), bufs_.end(), [](const Buf& a, const Buf& b) { return a.lc->driveRes != b.lc->driveRes ? a.lc->driveRes > b.lc->driveRes : a.area < b.area; });
  // Reference slew: the effort per stage (load over input capacitance) with the least latency for a
  // very large tree, i.e. the least delay / ln(effort). Small trees do better with fewer, slower
  // stages, so buildNet tries several multiples of it.
  const Buf& mid = bufs_[bufs_.size() / 2];
  double best = 1e30;
  base_ = 0.05;
  for (double f = 4; f <= 80; f *= 1.15) {
    double s = 0.05, d = 0, mc = mid.lc->ports[mid.lc->bufOut].maxCap;
    if (mc > 0 && f * mid.cin > mc) break;
    for (int i = 0; i < 8; i++) d = mid.delay(sta_, f * mid.cin, s, &s);
    if (d / std::log(f) < best) { best = d / std::log(f); base_ = 1.25 * s; }
  }
  if (o.maxSlew > 0) base_ = o.maxSlew;
  setSlew(base_);
  stageRef_ = stage_;
}

void ClockTree::setSlew(double s) {
  slew_ = s;
  if (sta_.sdc.maxTran > 0) slew_ = std::min(slew_, 0.8 * sta_.sdc.maxTran);
  const Buf& mid = bufs_[bufs_.size() / 2];
  stage_ = mid.delay(sta_, 6 * mid.cin, slew_);
  for (auto& b : bufs_) {
    double lo = 0, hi = b.lc->ports[b.lc->bufOut].maxCap > 0 ? b.lc->ports[b.lc->bufOut].maxCap : 200 * b.cin;
    for (int i = 0; i < 24; i++) { double c = (lo + hi) / 2, x; b.delay(sta_, c, slew_, &x); (x <= 0.9 * slew_ ? lo : hi) = c; }
    b.maxLoad = lo;
  }
}

Point ClockTree::centre(const std::vector<int>& v) const {
  // Between the middle of the box (equal wires) and the median (short wires).
  std::vector<int> x, y;
  for (int i : v) { x.push_back(nodes_[i].at.x); y.push_back(nodes_[i].at.y); }
  std::sort(x.begin(), x.end());
  std::sort(y.begin(), y.end());
  size_t n = x.size();
  int mx = (int)(((int64_t)x[(n - 1) / 2] + x[n / 2]) / 2), my = (int)(((int64_t)y[(n - 1) / 2] + y[n / 2]) / 2);
  int bx = (int)(((int64_t)x[0] + x[n - 1]) / 2), by = (int)(((int64_t)y[0] + y[n - 1]) / 2);
  return Point((int)(((int64_t)mx + bx) / 2), (int)(((int64_t)my + by) / 2));
}

ClockTree::Load ClockTree::loadOf(const std::vector<int>& v, Point from, std::vector<double>* elm) const {
  Load L;
  std::vector<Point> p = {from};
  for (int i : v) p.push_back(nodes_[i].at);
  SteinerTree t = steinerTree(p, 0.2);
  std::vector<int> ord = t.topoOrder();
  const WireRc& w = sta_.par.clock;
  double um = 1.0 / db_.tech.dbu;
  std::vector<double> c(t.pts.size(), 0), e(t.pts.size(), 0);
  for (size_t i = 0; i < v.size(); i++) c[i + 1] += nodes_[v[i]].cap;
  std::vector<double> len(t.pts.size(), 0);
  for (int k : ord) if (t.parent[k] >= 0) {
    len[k] = manhattan(t.pts[k], t.pts[t.parent[k]]) * um;
    c[k] += len[k] * w.c / 2;
    c[t.parent[k]] += len[k] * w.c / 2;
  }
  std::vector<double> d = c;
  for (size_t i = ord.size(); i-- > 0;) if (t.parent[ord[i]] >= 0) d[t.parent[ord[i]]] += d[ord[i]];
  L.cap = d[0];
  L.latMin = 1e30;
  for (int k : ord) if (t.parent[k] >= 0) e[k] = e[t.parent[k]] + len[k] * w.r * d[k];
  if (elm) elm->assign(e.begin() + 1, e.begin() + 1 + v.size());
  for (size_t i = 0; i < v.size(); i++) {
    double x = e[i + 1];
    L.elmore = std::max(L.elmore, x);
    L.lat = std::max(L.lat, nodes_[v[i]].lat + 0.9 * x);
    L.latMin = std::min(L.latMin, nodes_[v[i]].latMin + 0.9 * x);
  }
  return L;
}

// Compact groups within the limits: recursive cuts, then moves and exchanges between neighbours.
std::vector<std::vector<int>> ClockTree::cluster(const std::vector<int>& items, int maxN, double maxCap, double maxDiam) {
  const double um = 1.0 / db_.tech.dbu, wc = sta_.par.clock.c;
  std::vector<std::vector<int>> out;
  auto boxOf = [&](const std::vector<int>& v) { Rect r = Rect::empty(); for (int i : v) r.merge(nodes_[i].at); return r; };
  auto wire = [&](const std::vector<int>& v) {  // expected Steiner length
    Rect r = boxOf(v);
    double h = (r.w() + (double)r.h()) * um;
    return h * std::max(1.0, 0.45 + 0.28 * std::sqrt((double)v.size()));
  };
  auto capOf = [&](const std::vector<int>& v) { double c = wire(v) * wc; for (int i : v) c += nodes_[i].cap; return c; };
  auto fits = [&](const std::vector<int>& v) {
    if ((int)v.size() > maxN) return false;
    if (v.size() == 1) return true;
    Rect r = boxOf(v);
    return (r.w() + (double)r.h()) * um <= maxDiam && capOf(v) <= maxCap;
  };
  std::vector<std::vector<int>> st = {items};
  while (!st.empty()) {
    std::vector<int> v = std::move(st.back());
    st.pop_back();
    if (fits(v)) { out.push_back(v); continue; }
    Rect r = boxOf(v);
    bool byX = r.w() >= r.h();
    std::sort(v.begin(), v.end(), [&](int a, int b) {
      const Point &p = nodes_[a].at, &q = nodes_[b].at;
      int ka = byX ? p.x : p.y, kb = byX ? q.x : q.y;
      return ka != kb ? ka < kb : a < b;
    });
    // Split into parts that are multiples of a full cluster.
    int k = std::max(2, (int)std::ceil(std::max((double)v.size() / maxN, capOf(v) / maxCap)));
    size_t cut = (size_t)std::llround((double)v.size() * (k / 2) / k);
    cut = std::max<size_t>(1, std::min(v.size() - 1, cut));
    st.emplace_back(v.begin(), v.begin() + cut);
    st.emplace_back(v.begin() + cut, v.end());
  }
  if (out.size() < 2) return out;
  std::vector<Point> c(out.size());
  std::map<int, int> of;
  for (int pass = 0; pass < 12; pass++) {
    for (size_t k = 0; k < out.size(); k++) c[k] = centre(out[k]);
    // Grid over the centres for neighbour lookup.
    Rect b = Rect::empty();
    for (auto& p : c) b.merge(p);
    int g = std::max(1, (int)std::sqrt((double)out.size() / 2));
    double gw = std::max(1.0, (double)b.w() / g), gh = std::max(1.0, (double)b.h() / g);
    std::vector<std::vector<int>> cell(g * g);
    auto gx = [&](double x) { return std::max(0, std::min(g - 1, (int)((x - b.lx) / gw))); };
    auto gy = [&](double y) { return std::max(0, std::min(g - 1, (int)((y - b.ly) / gh))); };
    for (size_t k = 0; k < c.size(); k++) cell[gy(c[k].y) * g + gx(c[k].x)].push_back((int)k);
    int moves = 0;
    for (size_t k = 0; k < out.size(); k++)
      for (size_t ii = 0; ii < out[k].size(); ii++) {
        int i = out[k][ii];
        Point p = nodes_[i].at;
        double d0 = manhattan(p, c[k]);
        int X = gx(p.x), Y = gy(p.y);
        double bestGain = 0.02 * d0;
        int bestTo = -1, bestBack = -1;
        for (int y = std::max(0, Y - 1); y <= std::min(g - 1, Y + 1); y++)
          for (int x = std::max(0, X - 1); x <= std::min(g - 1, X + 1); x++)
            for (int t : cell[y * g + x]) {
              if (t == (int)k) continue;
              double g1 = d0 - manhattan(p, c[t]);
              if (g1 <= bestGain - 1) continue;
              std::vector<int> n = out[t];
              n.push_back(i);
              if (out[k].size() > 1 && g1 > bestGain && fits(n)) { bestGain = g1; bestTo = t; bestBack = -1; continue; }
              for (size_t j = 0; j < out[t].size(); j++) {
                int q = out[t][j];
                double g2 = g1 + manhattan(nodes_[q].at, c[t]) - manhattan(nodes_[q].at, c[k]);
                if (g2 <= bestGain) continue;
                std::vector<int> a = out[t], b2 = out[k];
                a[j] = i;
                b2[ii] = q;
                if (fits(a) && fits(b2)) { bestGain = g2; bestTo = t; bestBack = (int)j; }
              }
            }
        if (bestTo < 0) continue;
        moves++;
        if (bestBack >= 0) std::swap(out[k][ii], out[bestTo][bestBack]);
        else { out[bestTo].push_back(i); out[k].erase(out[k].begin() + ii); ii--; if (out[k].empty()) break; }
      }
    if (moves == 0) break;
  }
  out.erase(std::remove_if(out.begin(), out.end(), [](const std::vector<int>& v) { return v.empty(); }), out.end());
  return out;
}

// Clock nets below a net, deepest first.
void ClockTree::collect(int net, std::vector<int>& order, std::vector<char>& seen) {
  if (net < 0 || seen[net]) return;
  seen[net] = 1;
  for (int p : db_.nets[net].pins) {
    int i = db_.pins[p].inst;
    if (i < 0 || db_.isDriver(p) || sta_.isRegClk(p)) {
      // An ICG has a clock pin too, but the clock goes on behind it.
      const LibCell* lc = i >= 0 ? sta_.cell(i) : nullptr;
      if (!lc || db_.isDriver(p) || !lc->isICG) continue;
    }
    const LibCell* lc = sta_.cell(i);
    int pt = lc ? sta_.portOfPin(p) : -1;
    if (pt < 0) continue;
    for (int ai : lc->arcsFrom[pt]) {
      const LibArc& a = lc->arcs[ai];
      if (isCheckArc(a.type) || a.type == ArcType::CLKQ_RISE || a.type == ArcType::CLKQ_FALL) continue;
      int q = sta_.pinOfPort(i, a.to);
      if (q >= 0 && db_.pins[q].net >= 0 && sta_.isClockNet(db_.pins[q].net)) collect(db_.pins[q].net, order, seen);
    }
  }
  order.push_back(net);
}

// Builds the levels above the sinks; cur are the sinks without latency, wait the branches.
std::vector<int> ClockTree::grow(int net, std::vector<int> cur, std::vector<int> wait, const CtsOptions& o, int& levels) {
  const int drv = db_.netDriver(net);
  const int di = db_.pins[drv].inst;
  const LibCell* dc = di >= 0 ? sta_.cell(di) : nullptr;
  const int dp = dc ? sta_.portOfPin(drv) : -1;
  const Point from = db_.pinLoc(drv);
  auto driverOk = [&](const std::vector<int>& v) {
    if (!dc || dp < 0) return v.size() == 1;  // ports drive exactly one buffer
    Load L = loadOf(v, from);
    double lim = sta_.capLimit(drv), s;
    sta_.cellDelay(*dc, dp, slew_, L.cap, &s);
    double tail = 2.2 / sta_.slewSpan() * L.elmore;
    return L.cap <= lim && std::sqrt(s * s + tail * tail) <= 1.1 * slew_ && (int)v.size() <= 64;
  };

  // Limits for the leaf clusters.
  const Buf& big = bufs_.back();
  double leafCap = 0;
  for (auto& b : bufs_) leafCap = std::max(leafCap, b.maxLoad);
  int leafN = o.clusterSize > 0 ? o.clusterSize : 30;
  double avgCin = 0;
  for (int i : cur) avgCin += nodes_[i].cap;
  avgCin = cur.empty() ? bufs_[0].cin : avgCin / cur.size();
  // Half of the load of a middle buffer goes into the wires.
  double midLoad = bufs_[(bufs_.size() * 2) / 3].maxLoad;
  double diam = o.clusterDiameter > 0 ? o.clusterDiameter : 0.45 * midLoad / std::max(1e-9, sta_.par.clock.c) / 1.6;
  leafCap = std::min(leafCap, o.clusterSize > 0 ? leafCap : midLoad);

  int level = 0;
  double top = 0;  // latency of the nodes of the current level
  while (true) {
    // Branches whose latency has been reached join here.
    std::vector<int> later;
    for (int i : wait) (nodes_[i].lat <= top + 0.5 * stage_ ? cur : later).push_back(i);
    wait = later;
    if (cur.empty()) { top = 1e30; for (int i : wait) top = std::min(top, nodes_[i].lat); continue; }
    if (wait.empty() && ((!dc && cur.size() == 1 && nodes_[cur[0]].buf >= 0) || (dc && driverOk(cur)))) break;
    if (!dc && wait.empty() && cur.size() == 1 && nodes_[cur[0]].lat > 0.5 * stage_) break;  // a port that feeds one gate
    std::vector<std::vector<int>> C;
    if (level == 0) C = cluster(cur, leafN, leafCap, diam);
    else {
      double reach = 0.6 * big.maxLoad / std::max(1e-9, sta_.par.clock.c);
      C = cluster(cur, 24, 0.9 * big.maxLoad, std::min(reach, 40 * diam));
    }
    bool stuck = C.size() == cur.size() && cur.size() > 1 && level > 0;
    // Buffers of a level get similar delays: the slowest cluster sets the target.
    struct Choice { int buf; double lat, latMin, cap; };
    std::vector<std::vector<Choice>> opt(C.size());
    std::vector<Point> at(C.size());
    double target = 0;
    Point mid = centre(cur);
    for (size_t k = 0; k < C.size(); k++) {
      at[k] = centre(C[k]);
      if (stuck || (C[k].size() == 1 && level > 0)) {
        // Too far apart to share a buffer: walk towards the middle of the tree.
        double lim = 0.5 * big.maxLoad / std::max(1e-9, sta_.par.clock.c) * db_.tech.dbu, d = manhattan(at[k], mid);
        double f = d > 0 ? std::min(0.5, lim / d) : 0;
        at[k] = Point((int)(at[k].x + f * (mid.x - at[k].x)), (int)(at[k].y + f * (mid.y - at[k].y)));
      }
      Load L = loadOf(C[k], at[k]);
      double tail = 2.2 / sta_.slewSpan() * L.elmore, best = 1e30;
      for (int pass = 0; pass < 2 && opt[k].empty(); pass++)
        for (size_t b = 0; b < bufs_.size(); b++) {
          double s, d = bufs_[b].delay(sta_, L.cap, slew_, &s), mc = bufs_[b].lc->ports[bufs_[b].lc->bufOut].maxCap;
          bool ok = (mc <= 0 || L.cap <= mc) && std::sqrt(s * s + tail * tail) <= slew_;
          if (!ok && (pass == 0 || b + 1 != bufs_.size())) continue;
          opt[k].push_back({(int)b, L.lat + d, L.latMin + d, L.cap});
          best = std::min(best, L.lat + d);
        }
      target = std::max(target, best);
    }
    std::vector<int> next;
    for (size_t k = 0; k < C.size(); k++) {
      const Choice* p = nullptr;
      double bc = 1e30;
      for (auto& c : opt[k]) {
        double off = std::fabs(0.5 * (c.lat + c.latMin) - target) / stage_ + 0.02 * bufs_[c.buf].area / bufs_[0].area;
        if (off < bc) { bc = off; p = &c; }
      }
      Node n;
      n.buf = p->buf;
      n.at = at[k];
      n.cap = bufs_[p->buf].cin;
      n.lat = p->lat;
      n.latMin = p->latMin;
      n.level = level + 1;
      n.kids = C[k];
      nodes_.push_back(n);
      next.push_back((int)nodes_.size() - 1);
    }
    cur = next;
    top = target;
    level++;
    if (level > 40) fail("CTS", 5, "net %s: the tree does not converge", db_.nets[net].name.c_str());
  }
  if (o.rootBuffer >= 0 && !dc && cur.size() == 1 && nodes_[cur[0]].buf >= 0)
    for (size_t b = 0; b < bufs_.size(); b++) if (bufs_[b].macro == o.rootBuffer) nodes_[cur[0]].buf = (int)b;
  levels = level;
  return cur;
}

// Arrival times at the sinks with real slews, from the driver of the net downwards.
void ClockTree::evaluate(int net, const std::vector<int>& top, double& lo, double& hi, double& cap) const {
  const int drv = db_.netDriver(net), di = db_.pins[drv].inst;
  const LibCell* dc = di >= 0 ? sta_.cell(di) : nullptr;
  const int dp = dc ? sta_.portOfPin(drv) : -1;
  lo = 1e30; hi = -1e30; cap = 0;
  struct Job { const std::vector<int>* kids; Point at; const Buf* buf; double t, slew; };
  std::vector<Job> st = {{&top, db_.pinLoc(drv), nullptr, 0, dc ? slew_ : 0.0}};
  const double tail = 2.2 / sta_.slewSpan();
  while (!st.empty()) {
    Job j = st.back();
    st.pop_back();
    std::vector<double> el;
    Load L = loadOf(*j.kids, j.at, &el);
    cap += L.cap;
    double s = j.slew, d = j.buf ? j.buf->delay(sta_, L.cap, j.slew, &s) : dc && dp >= 0 ? sta_.cellDelay(*dc, dp, j.slew, L.cap, &s) : 0;
    for (size_t k = 0; k < j.kids->size(); k++) {
      const Node& n = nodes_[(*j.kids)[k]];
      double t = j.t + d + 0.9 * el[k];
      if (n.buf < 0) { lo = std::min(lo, t + n.latMin); hi = std::max(hi, t + n.lat); continue; }
      st.push_back({&n.kids, n.at, &bufs_[n.buf], t, std::sqrt(s * s + tail * tail * el[k] * el[k])});
    }
  }
}

void ClockTree::buildNet(int net, const CtsOptions& o) {
  int drv = db_.netDriver(net);
  if (drv < 0) return;
  nodes_.clear();
  int regs = 0;
  double sinkCap = 0, sinkLimit = kUnset;
  for (int p : db_.nets[net].pins) {
    if (p == drv || !db_.pinPlaced(p)) continue;
    int i = db_.pins[p].inst;
    const LibCell* lc = i >= 0 ? sta_.cell(i) : nullptr;
    int pt = lc ? sta_.portOfPin(p) : -1;
    Node n;
    n.pin = p;
    n.at = db_.pinLoc(p);
    n.cap = std::max(sta_.pinCap(p, 0), sta_.pinCap(p, 1));
    bool through = false, reg = i >= 0 && sta_.isRegClk(p);
    if (lc && pt >= 0 && (!reg || lc->isICG))
      for (int ai : lc->arcsFrom[pt]) {
        const LibArc& a = lc->arcs[ai];
        if (isCheckArc(a.type) || a.type == ArcType::CLKQ_RISE || a.type == ArcType::CLKQ_FALL) continue;
        int q = sta_.pinOfPort(i, a.to), m = q >= 0 ? db_.pins[q].net : -1;
        if (m < 0 || !sta_.isClockNet(m)) continue;
        through = true;
        // Delay of the gate with the load it has after its own tree was built.
        double c = 0;
        for (int x : db_.nets[m].pins) if (!db_.isDriver(x)) c += std::max(sta_.pinCap(x, 0), sta_.pinCap(x, 1));
        std::vector<Point> pts = {db_.pinLoc(q)};
        for (int x : db_.nets[m].pins) if (!db_.isDriver(x)) pts.push_back(db_.pinLoc(x));
        c += steinerTree(pts).length() / (double)db_.tech.dbu * sta_.par.clock.c;
        double d = sta_.cellDelay(*lc, a.to, slew_, c, nullptr, pt);
        n.lat = std::max(n.lat, d + netLat_[m]);
        n.latMin = n.latMin == 0 ? d + netLatMin_[m] : std::min(n.latMin, d + netLatMin_[m]);
      }
    if (!reg && !through) continue;  // the clock as data stays on the root net
    if (reg && !through) regs++;
    nodes_.push_back(n);
    sinkCap += n.cap;
    sinkLimit = std::min(sinkLimit, sta_.slewLimit(p));
  }
  sinks_ += regs;
  db_.nets[net].use = Use::CLOCK;
  netLat_[net] = netLatMin_[net] = 0;
  if (nodes_.empty()) return;

  // Try a few slew targets and keep the tree with the least latency, skew and capacitance.
  const std::vector<Node> sinks = nodes_;
  std::vector<Node> bestNodes;
  std::vector<int> bestTop;
  double bestCost = 1e30, keepLo = 0, keepHi = 0;
  int bestLevels = 0;
  for (double f : {1.0, 1.4, 1.9, 2.6, 3.5}) {
    if (o.maxSlew > 0 && f > 1) break;
    if (f * base_ > 0.8 * sinkLimit) { if (f > 1) break; }
    setSlew(f * base_);
    nodes_ = sinks;
    std::vector<int> cur, wait;
    for (size_t i = 0; i < nodes_.size(); i++) (nodes_[i].lat > 0.5 * stage_ ? wait : cur).push_back((int)i);
    int lv = 0;
    std::vector<int> top = grow(net, cur, wait, o, lv);
    double lo, hi, cap;
    evaluate(net, top, lo, hi, cap);
    double cost = hi + 2 * (hi - lo) + 0.25 * stageRef_ * cap / std::max(1e-9, sinkCap);
    if (getenv("CTS_DEBUG")) out("   slew %.3f: levels %d nodes %zu latency %.4f..%.4f cap %.4f cost %.4f", slew_, lv, nodes_.size() - sinks.size(), lo, hi, cap, cost);
    if (cost < bestCost) { bestCost = cost; bestNodes = nodes_; bestTop = top; bestLevels = lv; keepLo = lo; keepHi = hi; }
  }
  nodes_ = bestNodes;
  netLat_[net] = keepHi;
  netLatMin_[net] = keepLo;
  levels_ = std::max(levels_, bestLevels);
  if (bestLevels > 0) treeNets_++;
  insert(net, bestTop);
}

void ClockTree::insert(int net, const std::vector<int>& top) {
  std::string base;
  for (char c : db_.nets[net].name) base += isalnum((unsigned char)c) ? c : '_';
  std::map<int, int> count;
  int maxLevel = 0;
  for (auto& n : nodes_) maxLevel = std::max(maxLevel, n.level);
  std::vector<std::pair<int, int>> st;  // node, net that drives it
  for (int i : top) st.emplace_back(i, net);
  Rect core = db_.core.w() > 0 ? db_.core : db_.die;
  while (!st.empty()) {
    auto [i, from] = st.back();
    st.pop_back();
    const Node& n = nodes_[i];
    if (n.pin >= 0) {
      if (db_.pins[n.pin].net != from) { db_.disconnect(n.pin); db_.connect(n.pin, from); }
      continue;
    }
    const Buf& b = bufs_[n.buf];
    std::string tag = n.level == 1 ? strf("leaf_%d_%s", count[1]++, base.c_str()) : n.level == maxLevel && top.size() == 1 ? strf("0_%s", base.c_str()) : strf("%d_%d_%s", maxLevel - n.level, count[n.level]++, base.c_str());
    std::string in = "clkbuf_" + tag, nn = "clknet_" + tag;
    if (db_.findInst(in) >= 0) in = db_.uniqueInstName(in + "_");
    if (db_.findNet(nn) >= 0) nn = db_.uniqueNetName(nn + "_");
    int id = db_.addInst(in, b.macro), o = db_.addNet(nn, Use::CLOCK);
    Inst& I = db_.insts[id];
    const Macro& M = db_.macros[b.macro];
    I.src = Src::DIST;
    I.stat = PStat::PLACED;
    I.x = std::max(core.lx, std::min(core.hx - M.w, n.at.x - M.w / 2));
    I.y = std::max(core.ly, std::min(core.hy - M.h, n.at.y - M.h / 2));
    sta_.bindMacros();
    db_.connect(sta_.pinOfPort(id, b.lc->bufIn), from);
    db_.connect(sta_.pinOfPort(id, b.lc->bufOut), o);
    made_++;
    for (int k : n.kids) st.emplace_back(k, o);
  }
}

int ClockTree::run(const CtsOptions& o) {
  Timer tm;
  prepare(o);
  made_ = sinks_ = levels_ = treeNets_ = 0;
  std::vector<int> roots = o.nets;
  if (roots.empty())
    for (auto& c : sta_.sdc.clocks) if (!c.dead) for (int p : c.pins) if (db_.pins[p].net >= 0) roots.push_back(db_.pins[p].net);
  std::vector<int> order;
  std::vector<char> seen(db_.nets.size(), 0);
  for (int n : roots) collect(n, order, seen);
  if (order.empty()) { warn("CTS", 6, "there is no clock net to build"); return 0; }
  // The clock pins of everything are known now; edits below do not change them.
  size_t cap = db_.nets.size();
  netLat_.assign(cap, 0);
  netLatMin_.assign(cap, 0);
  if (o.verbose) {
    std::string s;
    for (auto& b : bufs_) s += (s.empty() ? "" : " ") + b.lc->name;
    info("CTS", 10, "%zu clock nets, buffers: %s", order.size(), s.c_str());
  }
  for (int n : order) buildNet(n, o);
  db_.placeRev++;
  sta_.par.invalidateAll();
  sta_.invalidate();
  if (o.verbose) info("CTS", 11, "%d sinks, %d buffers in up to %d levels, %.1fs", sinks_, made_, levels_, tm.sec());
  metric("cts_buffers", made_);
  metric("cts_sinks", sinks_);
  return made_;
}

double ClockTree::tune(const CtsOptions& o) {
  Timer tm;
  prepare(o);
  // Leaf buffers are the ones that drive register clock pins.
  std::vector<std::pair<int, bool>> was;  // clocks that were ideal
  for (size_t c = 0; c < sta_.sdc.clocks.size(); c++) if (!sta_.sdc.clocks[c].propagated) { was.emplace_back((int)c, false); sta_.sdc.clocks[c].propagated = true; }
  if (!was.empty()) sta_.invalidate();
  sta_.update();
  std::map<int, std::vector<int>> leaf;  // buffer -> register pins
  std::map<int, int> clockOf;
  for (size_t i = 0; i < db_.insts.size(); i++) {
    const LibCell* lc = db_.insts[i].dead ? nullptr : sta_.cell((int)i);
    if (!lc || lc->isICG || (!lc->isSeq() && !lc->isMacro)) continue;
    for (int p : db_.insts[i].pins) {
      if (!sta_.isRegClk(p) || db_.pins[p].net < 0) continue;
      int d = db_.netDriver(db_.pins[p].net), b = d >= 0 ? db_.pins[d].inst : -1;
      if (b < 0 || !sta_.cell(b) || !sta_.cell(b)->isBuf) continue;
      leaf[b].push_back(p);
      clockOf[b] = sta_.clockOfPin(p);
    }
  }
  auto skewOf = [&](std::map<int, std::pair<double, double>>* range) {
    std::map<int, std::pair<double, double>> r;
    for (auto& kv : leaf) for (int p : kv.second) {
      double a = sta_.clockArrival(p, MAX);
      auto it = r.emplace(clockOf[kv.first], std::make_pair(a, a)).first;
      it->second.first = std::min(it->second.first, a);
      it->second.second = std::max(it->second.second, a);
    }
    double s = 0;
    for (auto& kv : r) s = std::max(s, kv.second.second - kv.second.first);
    if (range) *range = r;
    return s;
  };
  std::map<int, std::pair<double, double>> range;
  double s0 = skewOf(&range), best = s0;
  int resized = 0;
  std::map<int, int> bestM;
  for (auto& kv : leaf) bestM[kv.first] = db_.insts[kv.first].macro;
  for (int pass = 0; pass < 8 && !leaf.empty(); pass++) {
    // Pull every leaf towards the middle latency of its clock.
    std::map<int, std::vector<double>> all;
    for (auto& kv : leaf) { double a = 0; for (int p : kv.second) a += sta_.clockArrival(p, MAX); all[clockOf[kv.first]].push_back(a / kv.second.size()); }
    std::map<int, double> goal;
    for (auto& kv : all) { std::sort(kv.second.begin(), kv.second.end()); goal[kv.first] = kv.second[kv.second.size() / 2]; }
    int changed = 0;
    std::vector<std::pair<int, int>> todo;
    for (auto& kv : leaf) {
      int b = kv.first;
      const LibCell* c0 = sta_.cell(b);
      double lo = 1e30, hi = -1e30;
      for (int p : kv.second) { double a = sta_.clockArrival(p, MAX); lo = std::min(lo, a); hi = std::max(hi, a); }
      double off = 0.5 * (lo + hi) - goal[clockOf[b]];
      int in = sta_.pinOfPort(b, c0->bufIn), q = sta_.pinOfPort(b, c0->bufOut);
      double sl = sta_.pinSlew(in), ld = sta_.netCap(db_.pins[q].net), d0 = 0;
      Buf now;
      now.lc = c0;
      d0 = now.delay(sta_, ld, sl);
      if (getenv("CTS_DEBUG") && pass == 0) out("   leaf %s %s load %.4f slew %.4f sinks %zu: %.4f..%.4f off %.4f", db_.insts[b].name.c_str(), c0->name.c_str(), ld, sl, kv.second.size(), lo, hi, off);
      int pick = -1;
      double err = std::fabs(off) - 0.02 * stage_;
      for (auto& x : bufs_) {
        if (x.macro == db_.insts[b].macro) continue;
        double s, d = x.delay(sta_, ld, sl, &s), mc = x.lc->ports[x.lc->bufOut].maxCap;
        if (s > 1.1 * slew_ || (mc > 0 && ld > mc)) continue;
        double e = std::fabs(off + d - d0);
        if (e < err) { err = e; pick = x.macro; }
      }
      if (pick >= 0) todo.emplace_back(b, pick);
    }
    for (auto& t : todo) {
      Inst& I = db_.insts[t.first];
      int old = I.macro, w = db_.instW(I);
      if (!db_.swapMacro(t.first, t.second)) continue;
      I.x += (w - db_.instW(I)) / 2;
      sta_.instResized(t.first, old);
      changed++;
    }
    if (!changed) break;
    resized += changed;
    double s = skewOf(nullptr);
    if (s < best - 1e-6) { best = s; for (auto& kv : leaf) bestM[kv.first] = db_.insts[kv.first].macro; }
  }
  for (auto& kv : bestM) if (db_.insts[kv.first].macro != kv.second) {
    Inst& I = db_.insts[kv.first];
    int old = I.macro, w = db_.instW(I);
    db_.swapMacro(kv.first, kv.second);
    I.x += (w - db_.instW(I)) / 2;
    sta_.instResized(kv.first, old);
  }
  double s1 = skewOf(&range);
  if (o.verbose) {
    for (auto& r : range) info("CTS", 12, "clock %s: latency %.4f to %.4f, skew %.4f", sta_.sdc.clocks[r.first].name.c_str(), r.second.first / sta_.timeUnit, r.second.second / sta_.timeUnit, (r.second.second - r.second.first) / sta_.timeUnit);
    info("CTS", 13, "skew before tuning %.4f, after %.4f, %.1fs", s0 / sta_.timeUnit, s1 / sta_.timeUnit, tm.sec());
  }
  metric("cts_skew", s1 / sta_.timeUnit);
  for (auto& w : was) sta_.sdc.clocks[w.first].propagated = false;
  if (!was.empty()) sta_.invalidate();
  return s1;
}

}  // namespace hue

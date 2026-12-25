#include "gpl/gpl.h"

#include <algorithm>
#include <cmath>
#include <random>

#include "gpl/fft.h"
#include "util/log.h"
#include "util/parallel.h"

namespace hue {

namespace {

class Placer {
 public:
  Placer(Db& d, Sta* s, const GplOptions& o) : db(d), sta(s), opt(o) {}
  void run();

 private:
  Db& db;
  Sta* sta;
  GplOptions opt;

  struct NPin { int node; float dx, dy; };  // node -1: fixed, dx/dy absolute
  int nMov = 0, nNode = 0;  // movable cells, plus fillers
  std::vector<int> inst;    // per movable cell
  std::vector<float> w, h;  // placement size (with padding), in units
  std::vector<float> infl;  // area inflation for routability
  std::vector<float> npin;  // sum of net weights
  std::vector<int> netOf, netStart;
  std::vector<NPin> pins;
  std::vector<float> nw;    // net weight
  std::vector<int> cellPinStart, cellPins;  // pins of each movable cell
  std::vector<int> pinDb;                   // database pin

  double unit = 1;  // dbu per unit
  Rect core;
  int nx = 0, ny = 0;
  float bw = 0, bh = 0, X0 = 0, Y0 = 0, X1 = 0, Y1 = 0;
  std::vector<float> fixedArea;  // per bin
  std::vector<float> rho, ex, ey, movArea;
  double target = 0.7, totalMov = 0;
  float gamma = 1;
  std::unique_ptr<Poisson> poisson;

  void collect();
  void buildNets();
  void makeBins();
  void makeFillers();
  double wirelength(const std::vector<float>& x, const std::vector<float>& y, std::vector<float>* gx, std::vector<float>* gy);
  double hpwl(const std::vector<float>& x, const std::vector<float>& y);
  double density(const std::vector<float>& x, const std::vector<float>& y, std::vector<float>* gx, std::vector<float>* gy);
  void clampPos(std::vector<float>& x, std::vector<float>& y);
  void writeBack(const std::vector<float>& x, const std::vector<float>& y);
  void timingWeights();
  bool inflate(const std::vector<float>& x, const std::vector<float>& y);
  std::vector<float> pgx, pgy;  // per pin gradients
  int hugeNet = 2000;
};

void Placer::collect() {
  if (db.rows.empty()) fail("GPL", 1, "create the floorplan before placement");
  core = Rect::empty();
  for (auto& r : db.rows) core.merge(Rect(r.x, r.y, r.x + r.n * r.step, r.y + db.tech.sites[r.site].h));
  unit = db.siteWidth();
  X0 = (float)(core.lx / unit); X1 = (float)(core.hx / unit);
  Y0 = (float)(core.ly / unit); Y1 = (float)(core.hy / unit);
  int pad = opt.padLeft + opt.padRight;
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat == PStat::FIXED) continue;
    if (!db.mac(I).isCore()) { if (I.stat == PStat::NONE) fail("GPL", 2, "macro %s is not placed", I.name.c_str()); continue; }
    inst.push_back((int)i);
    w.push_back((float)(db.mac(I).w / unit) + pad);
    h.push_back((float)(db.mac(I).h / unit));
  }
  nMov = (int)inst.size();
  if (!nMov) fail("GPL", 3, "there is nothing to place");
}

void Placer::buildNets() {
  std::vector<int> nodeOf(db.insts.size(), -1);
  for (int i = 0; i < nMov; i++) nodeOf[inst[i]] = i;
  netStart.push_back(0);
  for (size_t n = 0; n < db.nets.size(); n++) {
    const Net& N = db.nets[n];
    if (N.dead || isPG(N.use) || N.use == Use::TIEOFF || N.pins.size() < 2 || (int)N.pins.size() > hugeNet) continue;
    size_t from = pins.size();
    bool mov = false, io = false;
    for (int p : N.pins) {
      const Pin& P = db.pins[p];
      NPin q;
      if (P.inst < 0) { io = true; if (opt.skipIo || !db.ports[P.term].placed) continue; }
      if (P.inst >= 0 && nodeOf[P.inst] >= 0) {
        // Pin offset from the cell centre in the unflipped orientation.
        const Macro& m = db.macOf(P.inst);
        const MTerm& t = m.terms[P.term];
        Rect b = Rect::empty();
        for (auto& s : t.shapes) if (db.tech.layers[s.layer].isRouting()) b.merge(s.r);
        if (b.isEmpty()) b = Rect(0, 0, m.w, m.h);
        q.node = nodeOf[P.inst];
        q.dx = (float)((b.center().x - m.w / 2.0) / unit);
        q.dy = 0;
        mov = true;
      } else {
        Point c = db.pinLoc(p);
        q.node = -1;
        q.dx = (float)(c.x / unit);
        q.dy = (float)(c.y / unit);
      }
      pins.push_back(q);
      pinDb.push_back(p);
    }
    (void)io;
    if (!mov || pins.size() - from < 2) { pins.resize(from); pinDb.resize(from); continue; }
    netOf.push_back((int)n);
    netStart.push_back((int)pins.size());
  }
  nw.assign(netOf.size(), 1.f);
  cellPinStart.assign(nMov + 1, 0);
  for (auto& p : pins) if (p.node >= 0) cellPinStart[p.node + 1]++;
  for (int i = 0; i < nMov; i++) cellPinStart[i + 1] += cellPinStart[i];
  cellPins.resize(cellPinStart[nMov]);
  std::vector<int> pos(cellPinStart.begin(), cellPinStart.end() - 1);
  for (size_t k = 0; k < pins.size(); k++) if (pins[k].node >= 0) cellPins[pos[pins[k].node]++] = (int)k;
  pgx.resize(pins.size());
  pgy.resize(pins.size());
}

void Placer::makeBins() {
  double W = X1 - X0, H = Y1 - Y0;
  int want = opt.bins;
  if (want <= 0) {
    // About one bin per cell, square-ish bins, at least about two rows high.
    double side = std::sqrt((double)nMov * 1.0);
    want = 16;
    while (want < 1024 && want * 1.42 < side) want *= 2;
  }
  nx = ny = want;
  double ar = W / H;
  while (ar > 1.9 && nx < 2048) { nx *= 2; ar /= 2; }
  while (ar < 0.53 && ny < 2048) { ny *= 2; ar *= 2; }
  bw = (float)(W / nx);
  bh = (float)(H / ny);
  poisson = std::make_unique<Poisson>(nx, ny, bw, bh);
  // Fixed area: everything that is not a row, plus fixed cells.
  size_t nb = (size_t)nx * ny;
  fixedArea.assign(nb, bw * bh);
  auto add = [&](double lx, double ly, double hx, double hy, double k) {
    lx = std::max<double>(lx, X0); hx = std::min<double>(hx, X1); ly = std::max<double>(ly, Y0); hy = std::min<double>(hy, Y1);
    if (hx <= lx || hy <= ly) return;
    int a = std::max(0, (int)((lx - X0) / bw)), b = std::min(nx - 1, (int)((hx - X0) / bw)), c = std::max(0, (int)((ly - Y0) / bh)), d = std::min(ny - 1, (int)((hy - Y0) / bh));
    for (int y = c; y <= d; y++)
      for (int x = a; x <= b; x++) {
        double ox = std::min<double>(hx, X0 + (x + 1) * bw) - std::max<double>(lx, X0 + x * bw), oy = std::min<double>(hy, Y0 + (y + 1) * bh) - std::max<double>(ly, Y0 + y * bh);
        if (ox > 0 && oy > 0) fixedArea[(size_t)y * nx + x] += (float)(k * ox * oy);
      }
  };
  for (auto& r : db.rows) add(r.x / unit, r.y / unit, (r.x + (double)r.n * r.step) / unit, (r.y + (double)db.tech.sites[r.site].h) / unit, -1);
  for (size_t i = 0; i < db.insts.size(); i++) {
    const Inst& I = db.insts[i];
    if (I.dead || I.stat != PStat::FIXED || !db.mac(I).isCore()) continue;
    Rect b = db.instBox((int)i);
    add(b.lx / unit, b.ly / unit, b.hx / unit, b.hy / unit, 1);
  }
  for (auto& b : db.pblocks) add(b.r.lx / unit, b.r.ly / unit, b.r.hx / unit, b.r.hy / unit, b.maxDensity > 0 ? 1 - b.maxDensity : 1);
  for (auto& f : fixedArea) f = std::max(0.f, std::min(f, bw * bh));
}

void Placer::makeFillers() {
  double freeA = 0;
  for (float f : fixedArea) freeA += bw * bh - f;
  totalMov = 0;
  for (int i = 0; i < nMov; i++) totalMov += (double)w[i] * h[i];
  double uni = totalMov / freeA;
  if (opt.density > 0) {
    target = opt.density;
    if (target < uni) { warn("GPL", 4, "density %.2f is below the utilization, using %.2f", target, std::min(1.0, uni + 0.01)); target = std::min(1.0, uni + 0.01); }
  } else target = std::min(1.0, uni + (1 - uni) * opt.densityAddon + 0.01);
  if (uni > 1) fail("GPL", 5, "the cells need %.1f%% of the free row area", uni * 100);
  double fill = std::max(0.0, target * freeA - totalMov);
  // Filler size: average of the middle 80% of the cells.
  std::vector<float> ws(w.begin(), w.begin() + nMov);
  std::sort(ws.begin(), ws.end());
  double a = 0;
  int c = 0;
  for (size_t i = ws.size() / 20; i < ws.size() * 19 / 20 + 1 && i < ws.size(); i++) { a += ws[i]; c++; }
  float fw = (float)std::max(1.0, a / std::max(1, c)), fh = (float)(db.rowHeight() / unit);
  int nf = (int)(fill / (fw * fh));
  nNode = nMov + nf;
  w.resize(nNode, fw);
  h.resize(nNode, fh);
  infl.assign(nNode, 1.f);
  if (opt.verbose) {
    info("GPL", 6, "%d cells, %d nets, %d fillers, %d x %d bins of %.2f x %.2f um", nMov, (int)netOf.size(), nf, nx, ny, bw * unit / db.tech.dbu, bh * unit / db.tech.dbu);
    info("GPL", 7, "utilization of the free area %.1f%%, target density %.2f", 100 * uni, target);
  }
}

double Placer::hpwl(const std::vector<float>& x, const std::vector<float>& y) {
  std::vector<double> part(threadCount(), 0);
  parallelChunks((int)netOf.size(), [&](int b, int e, int t) {
    double s = 0;
    for (int n = b; n < e; n++) {
      float lx = 1e30f, hx = -1e30f, ly = 1e30f, hy = -1e30f;
      for (int k = netStart[n]; k < netStart[n + 1]; k++) {
        const NPin& p = pins[k];
        float px = p.node < 0 ? p.dx : x[p.node] + p.dx, py = p.node < 0 ? p.dy : y[p.node] + p.dy;
        lx = std::min(lx, px); hx = std::max(hx, px); ly = std::min(ly, py); hy = std::max(hy, py);
      }
      s += hx - lx + hy - ly;
    }
    part[t] += s;
  });
  double s = 0;
  for (double v : part) s += v;
  return s;
}

double Placer::wirelength(const std::vector<float>& x, const std::vector<float>& y, std::vector<float>* gx, std::vector<float>* gy) {
  float ig = 1 / gamma;
  parallelChunks((int)netOf.size(), [&](int b, int e, int) {
    std::vector<float> ep, en;
    for (int n = b; n < e; n++) {
      int s = netStart[n], cnt = netStart[n + 1] - s;
      ep.resize(cnt);
      en.resize(cnt);
      for (int d = 0; d < 2; d++) {
        const std::vector<float>& c = d ? y : x;
        std::vector<float>& g = d ? pgy : pgx;
        float lo = 1e30f, hi = -1e30f;
        for (int k = 0; k < cnt; k++) {
          const NPin& p = pins[s + k];
          float v = d ? (p.node < 0 ? p.dy : c[p.node] + p.dy) : (p.node < 0 ? p.dx : c[p.node] + p.dx);
          g[s + k] = v;
          lo = std::min(lo, v); hi = std::max(hi, v);
        }
        float sp = 0, sn = 0, sxp = 0, sxn = 0;
        for (int k = 0; k < cnt; k++) {
          float v = g[s + k];
          float a = std::exp((v - hi) * ig), z = std::exp((lo - v) * ig);
          ep[k] = a; en[k] = z;
          sp += a; sn += z; sxp += (v - lo) * a; sxn += (v - lo) * z;
        }
        float ip = 1 / (sp * sp), in = 1 / (sn * sn), W = nw[n];
        for (int k = 0; k < cnt; k++) {
          float v = g[s + k] - lo;
          float gp = ((1 + v * ig) * sp - ig * sxp) * ep[k] * ip, gn = ((1 - v * ig) * sn + ig * sxn) * en[k] * in;
          g[s + k] = W * (gp - gn);
        }
      }
    }
  });
  parallelChunks(nNode, [&](int b, int e, int) {
    for (int i = b; i < e; i++) {
      float a = 0, c = 0;
      if (i < nMov) for (int k = cellPinStart[i]; k < cellPinStart[i + 1]; k++) { a += pgx[cellPins[k]]; c += pgy[cellPins[k]]; }
      (*gx)[i] = a;
      (*gy)[i] = c;
    }
  });
  return 0;
}

// Fills rho and the field; returns the overflow ratio. Gradients point uphill.
double Placer::density(const std::vector<float>& x, const std::vector<float>& y, std::vector<float>* gx, std::vector<float>* gy) {
  size_t nb = (size_t)nx * ny;
  int T = threadCount();
  static thread_local std::vector<std::vector<float>> gridA, gridM;
  gridA.resize(T);
  gridM.resize(T);
  auto &GA = gridA, &GM = gridM;
  const float SQ = 1.41421356f;
  auto span = [&](int i, float& lx, float& hx, float& ly, float& hy, float& k) {
    float cw = std::max(w[i] * infl[i], bw * SQ), ch = std::max(h[i], bh * SQ);
    k = w[i] * infl[i] * h[i] / (cw * ch);
    lx = x[i] - cw / 2; hx = lx + cw; ly = y[i] - ch / 2; hy = ly + ch;
  };
  parallelChunks(nNode, [&](int b, int e, int t) {
    auto &A = GA[t], &M = GM[t];
    A.assign(nb, 0);
    M.assign(nb, 0);
    for (int i = b; i < e; i++) {
      float lx, hx, ly, hy, k;
      span(i, lx, hx, ly, hy, k);
      int x0 = std::max(0, (int)((lx - X0) / bw)), x1 = std::min(nx - 1, (int)((hx - X0) / bw)), y0 = std::max(0, (int)((ly - Y0) / bh)), y1 = std::min(ny - 1, (int)((hy - Y0) / bh));
      for (int q = y0; q <= y1; q++) {
        float oy = std::min(hy, Y0 + (q + 1) * bh) - std::max(ly, Y0 + q * bh);
        if (oy <= 0) continue;
        for (int p = x0; p <= x1; p++) {
          float ox = std::min(hx, X0 + (p + 1) * bw) - std::max(lx, X0 + p * bw);
          if (ox <= 0) continue;
          A[(size_t)q * nx + p] += ox * oy * k;
          if (i < nMov) M[(size_t)q * nx + p] += ox * oy * k;
        }
      }
    }
  }, 1024);
  rho.resize(nb);
  double over = 0;
  float ba = bw * bh, inv = 1 / ba;
  std::vector<double> part(T, 0);
  parallelChunks((int)nb, [&](int b, int e, int t) {
    double s = 0;
    for (int i = b; i < e; i++) {
      float a = 0, m = 0;
      for (int k = 0; k < T; k++) { if (GA[k].size() == nb) a += GA[k][i]; if (GM[k].size() == nb) m += GM[k][i]; }
      float cap = (float)((ba - fixedArea[i]) * target);
      s += std::max(0.f, m - cap);
      rho[i] = (a + fixedArea[i] * (float)target) * inv;
    }
    part[t] += s;
  }, 4096);
  for (int k = 0; k < T; k++) { GA[k].clear(); GM[k].clear(); }
  for (double v : part) over += v;
  if (gx) {
    poisson->solve(rho, ex, ey);
    parallelChunks(nNode, [&](int b, int e, int) {
      for (int i = b; i < e; i++) {
        float lx, hx, ly, hy, k, fx = 0, fy = 0;
        span(i, lx, hx, ly, hy, k);
        int x0 = std::max(0, (int)((lx - X0) / bw)), x1 = std::min(nx - 1, (int)((hx - X0) / bw)), y0 = std::max(0, (int)((ly - Y0) / bh)), y1 = std::min(ny - 1, (int)((hy - Y0) / bh));
        for (int q = y0; q <= y1; q++) {
          float oy = std::min(hy, Y0 + (q + 1) * bh) - std::max(ly, Y0 + q * bh);
          if (oy <= 0) continue;
          for (int p = x0; p <= x1; p++) {
            float ox = std::min(hx, X0 + (p + 1) * bw) - std::max(lx, X0 + p * bw);
            if (ox <= 0) continue;
            float a = ox * oy * k;
            fx += a * ex[(size_t)q * nx + p];
            fy += a * ey[(size_t)q * nx + p];
          }
        }
        (*gx)[i] = -fx;
        (*gy)[i] = -fy;
      }
    }, 1024);
  }
  return over / totalMov;
}

void Placer::clampPos(std::vector<float>& x, std::vector<float>& y) {
  for (int i = 0; i < nNode; i++) {
    float hw = std::min(w[i], X1 - X0) / 2, hh = h[i] / 2;
    x[i] = std::max(X0 + hw, std::min(X1 - hw, x[i]));
    y[i] = std::max(Y0 + hh, std::min(Y1 - hh, y[i]));
  }
}

void Placer::writeBack(const std::vector<float>& x, const std::vector<float>& y) {
  for (int i = 0; i < nMov; i++) {
    Inst& I = db.insts[inst[i]];
    const Macro& m = db.mac(I);
    I.o = Orient::N;
    I.x = (int)std::lround((x[i] - (w[i] / 2 - opt.padLeft)) * unit);
    I.x = std::max(core.lx, std::min(core.hx - m.w, I.x));
    I.y = (int)std::lround((y[i] - h[i] / 2) * unit);
    I.stat = PStat::PLACED;
  }
  db.placeRev++;
}

void Placer::timingWeights() {
  sta->par.invalidateAll();
  sta->invalidate();
  double wns = sta->worstSlack(MAX);
  double per = 0;
  for (auto& c : sta->sdc.clocks) if (!c.dead && (per == 0 || c.period < per)) per = c.period;
  if (wns > 0.05 * per || per == 0) return;
  // Nets within the worst part of the slack range pull harder.
  std::vector<float> sl(netOf.size(), kUnset);
  for (size_t n = 0; n < netOf.size(); n++) { int d = db.netDriver(netOf[n]); if (d >= 0) sl[n] = sta->pinSlack(d, MAX); }
  std::vector<float> s2;
  for (float s : sl) if (s < kUnset / 2) s2.push_back(s);
  if (s2.empty()) return;
  size_t k = s2.size() / 20;
  std::nth_element(s2.begin(), s2.begin() + k, s2.end());
  float th = std::max(s2[k], (float)(wns + 0.1 * per));
  th = std::min(th, (float)(0.05 * per));
  int cnt = 0;
  for (size_t n = 0; n < netOf.size(); n++) {
    float c = sl[n] < th ? (th - sl[n]) / (th - (float)wns + 1e-6f) : 0;
    if (c > 0) cnt++;
    float t = 1 + 1.5f * c;
    nw[n] = std::min(6.f, 0.5f * nw[n] + 0.5f * (nw[n] * t));
    if (c <= 0) nw[n] = std::max(1.f, nw[n] * 0.9f);
  }
  if (opt.verbose) info("GPL", 10, "timing: worst slack %.4f, %d nets pulled harder", wns / sta->timeUnit, cnt);
}

// Cells grow where the global router fills more than this share of the tracks.
static const float kHot = getenv("HOT") ? atof(getenv("HOT")) : 1.0f;
static const float kMaxInflation = getenv("MAXI") ? atof(getenv("MAXI")) : 2.0f;

bool Placer::inflate(const std::vector<float>& x, const std::vector<float>& y) {
  int gx, gy;
  std::vector<float> r;
  if (!opt.congestion(gx, gy, r)) return false;
  int hot = 0;
  double add = 0, lim = 0;
  double freeA = 0;
  for (float f : fixedArea) freeA += (bw * bh - f);
  for (int i = 0; i < nMov; i++) {
    int a = std::min(gx - 1, std::max(0, (int)((x[i] - X0) / (X1 - X0) * gx))), b = std::min(gy - 1, std::max(0, (int)((y[i] - Y0) / (Y1 - Y0) * gy)));
    float c = r[(size_t)b * gx + a];
    if (c <= kHot) continue;
    float t = std::min(kMaxInflation, infl[i] * std::min(1.4f, c * c / (kHot * kHot)));
    add += (t - infl[i]) * w[i] * h[i];
    infl[i] = t;
    hot++;
  }
  if (!hot) return false;
  // Take the extra area from the fillers.
  double fa = 0;
  for (int i = nMov; i < nNode; i++) fa += (double)w[i] * h[i] * infl[i];
  lim = std::max(0.0, fa - add);
  if (fa > 0) { float s = (float)(lim / fa); for (int i = nMov; i < nNode; i++) infl[i] *= std::max(0.02f, s); }
  if (add > fa) target = std::min(1.0, target + (add - fa) / freeA);
  if (opt.verbose) info("GPL", 11, "routability: %d cells in congested areas inflated, target density %.2f", hot, target);
  return true;
}

void Placer::run() {
  Timer tm;
  collect();
  if (opt.incremental) for (int i = 0; i < nMov; i++) if (db.insts[inst[i]].stat == PStat::NONE) opt.incremental = false;
  buildNets();
  makeBins();
  makeFillers();
  int N = nNode;
  std::vector<float> ux(N), uy(N), vx, vy, gx(N), gy(N), dx(N), dy(N), px(N), py(N), nvx(N), nvy(N), ngx(N), ngy(N), nux(N), nuy(N);
  std::mt19937 rng(7);
  std::normal_distribution<float> nd(0, 1);
  std::uniform_real_distribution<float> ud(0, 1);
  float cx = (X0 + X1) / 2, cy = (Y0 + Y1) / 2;
  for (int i = 0; i < nMov; i++) {
    if (opt.incremental) {
      const Inst& I = db.insts[inst[i]];
      ux[i] = (float)((I.x + db.mac(I).w / 2.0) / unit);
      uy[i] = (float)((I.y + db.mac(I).h / 2.0) / unit);
    } else { ux[i] = cx + nd(rng) * (X1 - X0) * 0.001f; uy[i] = cy + nd(rng) * (Y1 - Y0) * 0.001f; }
  }
  for (int i = nMov; i < N; i++) { ux[i] = X0 + ud(rng) * (X1 - X0); uy[i] = Y0 + ud(rng) * (Y1 - Y0); }
  clampPos(ux, uy);
  vx = ux; vy = uy;
  npin.assign(N, 0);
  auto weighPins = [&] {
    std::fill(npin.begin(), npin.end(), 0.f);
    for (size_t n = 0; n < netOf.size(); n++) for (int k = netStart[n]; k < netStart[n + 1]; k++) if (pins[k].node >= 0) npin[pins[k].node] += nw[n];
  };
  weighPins();

  double lambda = 0, over = 1;
  float baseG = 4.f * 0.5f * (bw + bh);
  auto setGamma = [&](double ov) {
    double k = ov > 1 ? 10.0 : ov < 0.1 ? 0.1 : std::pow(10.0, (ov - 0.1) * 20 / 9 - 1);
    gamma = (float)(baseG * k);
  };
  auto grad = [&](const std::vector<float>& x, const std::vector<float>& y, std::vector<float>& Gx, std::vector<float>& Gy) {
    wirelength(x, y, &Gx, &Gy);
    over = density(x, y, &dx, &dy);
    if (lambda == 0) {
      double a = 0, b = 0;
      for (int i = 0; i < N; i++) { a += std::fabs(Gx[i]) + std::fabs(Gy[i]); b += std::fabs(dx[i]) + std::fabs(dy[i]); }
      lambda = opt.lambda0 * a / std::max(1e-12, b);
      if (opt.incremental) lambda = 0.05 * a / std::max(1e-12, b);
    }
    float L = (float)lambda;
    parallelChunks(N, [&](int s, int e, int) {
      for (int i = s; i < e; i++) {
        float pc = std::max(1.f, npin[i] + L * w[i] * infl[i] * h[i]);
        Gx[i] = (Gx[i] + L * dx[i]) / pc;
        Gy[i] = (Gy[i] + L * dy[i]) / pc;
      }
    });
  };
  auto dist = [&](const std::vector<float>& ax, const std::vector<float>& ay, const std::vector<float>& bx, const std::vector<float>& by) {
    double s = 0;
    for (int i = 0; i < N; i++) { double p = ax[i] - bx[i], q = ay[i] - by[i]; s += p * p + q * q; }
    return std::sqrt(s / (2.0 * N));
  };

  density(vx, vy, nullptr, nullptr);
  setGamma(1.0);
  grad(vx, vy, gx, gy);
  // First step: a tiny probe move gives the Lipschitz estimate.
  for (int i = 0; i < N; i++) { px[i] = vx[i] - 0.1f * gx[i]; py[i] = vy[i] - 0.1f * gy[i]; }
  clampPos(px, py);
  grad(px, py, ngx, ngy);
  double step = dist(vx, vy, px, py) / std::max(1e-12, dist(gx, gy, ngx, ngy));
  double ak = 1, prevHpwl = hpwl(ux, uy), bestOver = 1e9, bestHpwl = 0;
  std::vector<float> bestX, bestY;
  double hpRef = 0;
  int timingStage = 0, congStage = 0, pinStage = 0;
  static const double tOv[] = {0.6, 0.45, 0.33, 0.25, 0.2, 0.16, 0.13};
  static const double pOv[] = {0.9, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.2, 0.15};
  static const double cOv[] = {0.35, 0.25, 0.18};
  int it = 0;
  double um = unit / db.tech.dbu;
  if (opt.verbose) out("  iter  overflow      HPWL(um)      density weight");
  int diverge = 0;
  const double kRef = 0.02;
  for (; it < opt.maxIter; it++) {
    double na = (1 + std::sqrt(4 * ak * ak + 1)) / 2, c = (ak - 1) / na;
    for (int bt = 0; bt < 10; bt++) {
      float s = (float)step, cf = (float)c;
      parallelChunks(N, [&](int b, int e, int) {
        for (int i = b; i < e; i++) {
          nux[i] = vx[i] - s * gx[i];
          nuy[i] = vy[i] - s * gy[i];
          float hw = w[i] / 2, hh = h[i] / 2;
          nux[i] = std::max(X0 + hw, std::min(X1 - hw, nux[i]));
          nuy[i] = std::max(Y0 + hh, std::min(Y1 - hh, nuy[i]));
          nvx[i] = nux[i] + cf * (nux[i] - ux[i]);
          nvy[i] = nuy[i] + cf * (nuy[i] - uy[i]);
          nvx[i] = std::max(X0 + hw, std::min(X1 - hw, nvx[i]));
          nvy[i] = std::max(Y0 + hh, std::min(Y1 - hh, nvy[i]));
        }
      });
      grad(nvx, nvy, ngx, ngy);
      double ns = dist(vx, vy, nvx, nvy) / std::max(1e-12, dist(gx, gy, ngx, ngy));
      if (ns > 0.95 * step || bt == 9) { step = ns; break; }
      step = ns;
    }
    std::swap(ux, nux); std::swap(uy, nuy);
    std::swap(vx, nvx); std::swap(vy, nvy);
    std::swap(gx, ngx); std::swap(gy, ngy);
    ak = na;
    double hp = hpwl(ux, uy);
    double ov = density(ux, uy, nullptr, nullptr);
    setGamma(ov);
    if (it % 10 == 0 && opt.verbose && it % 50 == 0) out("%6d  %8.3f  %12.1f  %12.3g", it, ov, hp * um, lambda);
    // Density weight follows the wire length growth.
    if (hpRef == 0) hpRef = std::sqrt(totalMov) * std::sqrt((double)netOf.size()) * 0.25;
    double ref = std::max(hp, hpRef) * kRef;
    double mu = std::pow(1.05, 1 - (hp - prevHpwl) / ref);
    mu = std::max(0.95, std::min(1.05, mu));
    lambda *= mu;
    prevHpwl = hp;
    if (ov < bestOver && ov < 0.3) { bestOver = ov; bestHpwl = hp; bestX = ux; bestY = uy; diverge = 0; }
    else if (ov < 0.3) diverge++;
    bool restart = false;
    if (opt.movePins && pinStage < 9 && ov < pOv[pinStage]) {
      while (pinStage < 9 && ov < pOv[pinStage]) pinStage++;
      writeBack(ux, uy);
      opt.movePins();
      for (size_t k = 0; k < pins.size(); k++) if (pins[k].node < 0 && db.pins[pinDb[k]].inst < 0) { Point q = db.pinLoc(pinDb[k]); pins[k].dx = (float)(q.x / unit); pins[k].dy = (float)(q.y / unit); }
      restart = true;
    }
    if (opt.timing && sta && timingStage < 7 && ov < tOv[timingStage]) {
      while (timingStage < 7 && ov < tOv[timingStage]) timingStage++;
      writeBack(ux, uy);
      timingWeights();
      weighPins();
      restart = true;
    }
    if (opt.routability && opt.congestion && congStage < 3 && ov < cOv[congStage]) {
      while (congStage < 3 && ov < cOv[congStage]) congStage++;
      writeBack(ux, uy);
      if (inflate(ux, uy)) { restart = true; bestOver = 1e9; lambda *= 0.7; }
    }
    if (restart) { grad(vx, vy, gx, gy); }
    if (ov <= opt.overflow && it > 20) break;
    if (diverge > 60 && ov > bestOver * 1.5) { warn("GPL", 12, "placement started to diverge, keeping the best solution (overflow %.3f)", bestOver); ux = bestX; uy = bestY; break; }
    if (!std::isfinite(hp)) fail("GPL", 13, "placement diverged");
  }
  if (it >= opt.maxIter && bestOver < 1e8) { ux = bestX; uy = bestY; (void)bestHpwl; }
  writeBack(ux, uy);
  double fin = hpwl(ux, uy);
  if (opt.verbose) out("%6d  %8.3f  %12.1f  %12.3g", it, density(ux, uy, nullptr, nullptr), fin * um, lambda);
  info("GPL", 14, "global placement: HPWL %.1f um, %d iterations, %.1fs", db.toUm(db.totalHpwl()), it, tm.sec());
  metric("gpl_hpwl_um", db.toUm(db.totalHpwl()));
}

}  // namespace

void globalPlace(Db& db, Sta* sta, const GplOptions& o) {
  Placer p(db, sta, o);
  p.run();
}

}  // namespace hue

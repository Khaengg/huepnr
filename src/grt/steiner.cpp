#include "grt/steiner.h"

#include <algorithm>
#include <climits>
#include <cstdint>

namespace hue {

int64_t SteinerTree::length() const {
  int64_t s = 0;
  for (size_t i = 0; i < pts.size(); i++) if (parent[i] >= 0) s += manhattan(pts[i], pts[parent[i]]);
  return s;
}
std::vector<int> SteinerTree::topoOrder() const {
  std::vector<std::vector<int>> ch(pts.size());
  std::vector<int> o;
  for (size_t i = 0; i < pts.size(); i++) if (parent[i] >= 0) ch[parent[i]].push_back((int)i);
  o.push_back(0);
  for (size_t k = 0; k < o.size(); k++) for (int c : ch[o[k]]) o.push_back(c);
  return o;
}

namespace {

inline int64_t dist(const Point& a, const Point& b) { return manhattan(a, b); }
inline int med(int a, int b, int c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); }

// Prim (alpha = 0) or Prim-Dijkstra tree over the points.
void primDijkstra(const std::vector<Point>& p, double alpha, std::vector<int>& par) {
  int n = (int)p.size();
  par.assign(n, -1);
  std::vector<double> key(n, 1e300);
  std::vector<int64_t> path(n, 0);
  std::vector<char> in(n, 0);
  key[0] = 0;
  for (int it = 0; it < n; it++) {
    int u = -1;
    for (int i = 0; i < n; i++) if (!in[i] && (u < 0 || key[i] < key[u])) u = i;
    in[u] = 1;
    if (par[u] >= 0) path[u] = path[par[u]] + dist(p[u], p[par[u]]);
    for (int i = 0; i < n; i++) {
      if (in[i]) continue;
      double k = alpha * path[u] + dist(p[u], p[i]);
      if (k < key[i]) { key[i] = k; par[i] = u; }
    }
  }
}

// Greedy edge merging: for a node with two neighbours a and b, the median point m saves
// d(u,a)+d(u,b)-(d(u,m)+d(m,a)+d(m,b)). Repeats until there is no gain.
void steinerize(SteinerTree& t) {
  bool again = true;
  int guard = 0;
  while (again && guard++ < 8) {
    again = false;
    size_t n = t.pts.size();
    std::vector<std::vector<int>> adj(n);
    for (size_t i = 0; i < n; i++) if (t.parent[i] >= 0) adj[t.parent[i]].push_back((int)i);
    for (size_t u = 0; u < n; u++) {
      for (;;) {
        std::vector<int> nb = adj[u];
        int pu = t.parent[u];
        if (pu >= 0) nb.push_back(pu);
        int64_t best = 0;
        int ba = -1, bb = -1;
        Point bm;
        for (size_t i = 0; i < nb.size(); i++)
          for (size_t j = i + 1; j < nb.size(); j++) {
            const Point &a = t.pts[nb[i]], &b = t.pts[nb[j]], &c = t.pts[u];
            Point m(med(a.x, b.x, c.x), med(a.y, b.y, c.y));
            int64_t g = dist(c, m);  // the shared part
            if (g > best) { best = g; ba = nb[i]; bb = nb[j]; bm = m; }
          }
        if (best <= 0) break;
        again = true;
        // Try to use an endpoint instead of a new node.
        if (bm == t.pts[ba] || bm == t.pts[bb]) {
          int via = bm == t.pts[ba] ? ba : bb, oth = via == ba ? bb : ba;
          // u - via - oth
          if (oth == pu) {           // parent becomes reachable through via: reverse u-via
            t.parent[via] = pu;
            t.parent[u] = via;
            auto& x = adj[pu]; std::replace(x.begin(), x.end(), (int)u, via);
            auto& y = adj[u]; y.erase(std::find(y.begin(), y.end(), via));
            adj[via].push_back((int)u);
          } else if (via == pu) {
            t.parent[oth] = pu;
            auto& y = adj[u]; y.erase(std::find(y.begin(), y.end(), oth));
            adj[pu].push_back(oth);
          } else {
            t.parent[oth] = via;
            auto& y = adj[u]; y.erase(std::find(y.begin(), y.end(), oth));
            adj[via].push_back(oth);
          }
          continue;
        }
        int m = (int)t.pts.size();
        t.pts.push_back(bm);
        t.parent.push_back(-1);
        adj.emplace_back();
        if (ba == pu || bb == pu) {
          int c = ba == pu ? bb : ba;
          t.parent[m] = pu;
          t.parent[u] = m;
          t.parent[c] = m;
          auto& x = adj[pu]; std::replace(x.begin(), x.end(), (int)u, m);
          auto& y = adj[u]; y.erase(std::find(y.begin(), y.end(), c));
          adj[m] = {(int)u, c};
        } else {
          t.parent[m] = (int)u;
          t.parent[ba] = m;
          t.parent[bb] = m;
          auto& y = adj[u];
          y.erase(std::find(y.begin(), y.end(), ba));
          y.erase(std::find(y.begin(), y.end(), bb));
          y.push_back(m);
          adj[m] = {ba, bb};
        }
      }
    }
  }
}

// Remove Steiner nodes of degree <= 2.
void cleanup(SteinerTree& t) {
  for (bool ch = true; ch;) {
    ch = false;
    std::vector<int> kids(t.pts.size(), 0), only(t.pts.size(), -1);
    for (size_t i = 0; i < t.pts.size(); i++) if (t.parent[i] >= 0) { kids[t.parent[i]]++; only[t.parent[i]] = (int)i; }
    for (size_t i = t.npins; i < t.pts.size(); i++) {
      if (t.parent[i] == -2) continue;
      if (kids[i] == 0) { t.parent[i] = -2; ch = true; break; }
      if (kids[i] == 1) { t.parent[only[i]] = t.parent[i]; t.parent[i] = -2; ch = true; break; }
    }
  }
  std::vector<int> id(t.pts.size(), -1);
  int k = 0;
  for (size_t i = 0; i < t.pts.size(); i++) if (t.parent[i] != -2) id[i] = k++;
  SteinerTree r;
  r.npins = t.npins;
  r.pts.resize(k);
  r.parent.resize(k);
  for (size_t i = 0; i < t.pts.size(); i++) {
    if (id[i] < 0) continue;
    r.pts[id[i]] = t.pts[i];
    r.parent[id[i]] = t.parent[i] < 0 ? -1 : id[t.parent[i]];
  }
  t = std::move(r);
}

int64_t mstLen(const std::vector<Point>& p) {
  int n = (int)p.size();
  std::vector<int64_t> key(n, INT64_MAX);
  std::vector<char> in(n, 0);
  int64_t s = 0;
  key[0] = 0;
  for (int it = 0; it < n; it++) {
    int u = -1;
    for (int i = 0; i < n; i++) if (!in[i] && (u < 0 || key[i] < key[u])) u = i;
    in[u] = 1;
    s += key[u];
    for (int i = 0; i < n; i++) if (!in[i]) key[i] = std::min(key[i], dist(p[u], p[i]));
  }
  return s;
}

}  // namespace

SteinerTree steinerTree(const std::vector<Point>& pins, double alpha) {
  SteinerTree t;
  int n = (int)pins.size();
  t.npins = n;
  t.pts = pins;
  t.parent.assign(n, -1);
  if (n <= 1) return t;
  if (n == 2) { t.parent[1] = 0; return t; }
  if (n == 3) {
    Point m(med(pins[0].x, pins[1].x, pins[2].x), med(pins[0].y, pins[1].y, pins[2].y));
    int hit = -1;
    for (int i = 0; i < 3; i++) if (m == pins[i]) { hit = i; break; }
    if (hit < 0) {
      t.pts.push_back(m);
      t.parent.push_back(0);
      t.parent[1] = t.parent[2] = 3;
    } else if (hit == 0) t.parent[1] = t.parent[2] = 0;
    else { t.parent[hit] = 0; t.parent[3 - hit] = hit; }
    return t;
  }
  std::vector<Point> work = pins;
  if (alpha == 0 && n <= 9) {
    // Iterated 1-Steiner on the Hanan grid.
    std::vector<int> xs, ys;
    for (auto& p : pins) { xs.push_back(p.x); ys.push_back(p.y); }
    std::sort(xs.begin(), xs.end()); xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
    std::sort(ys.begin(), ys.end()); ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
    int64_t cur = mstLen(work);
    for (int it = 0; it < n - 2; it++) {
      int64_t best = cur;
      Point bp;
      work.emplace_back();
      for (int x : xs)
        for (int y : ys) {
          work.back() = Point(x, y);
          int64_t l = mstLen(work);
          if (l < best) { best = l; bp = work.back(); }
        }
      if (best < cur) { work.back() = bp; cur = best; }
      else { work.pop_back(); break; }
    }
  }
  t.pts = work;
  primDijkstra(work, alpha, t.parent);
  steinerize(t);
  cleanup(t);
  return t;
}

}  // namespace hue

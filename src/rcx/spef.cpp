// SPEF (IEEE 1481) output and input.
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <queue>
#include <set>
#include <unordered_map>

#include "rcx/rcx.h"
#include "util/log.h"

namespace hue {

// Brackets stay plain only for the bits of bus ports. Every other net with brackets in its name is a
// single wire with an escaped name, which is also how write_verilog prints it.
struct Names {
  std::set<std::string> bus;
  explicit Names(const Db& db) { for (auto& p : db.ports) if (!p.dead && !p.name.empty() && p.name.back() == ']') bus.insert(p.name.substr(0, p.name.rfind('['))); }
  std::string operator()(const std::string& s) const {
    bool plain = !s.empty() && s.back() == ']' && bus.count(s.substr(0, s.rfind('[')));
    std::string r;
    for (char c : s) { if (!isalnum((unsigned char)c) && c != '_' && c != '/' && !(plain && (c == '[' || c == ']'))) r += '\\'; r += c; }
    return r;
  }
};

void writeSpef(const Db& db, const Extractor& x, const std::string& file) {
  const Names escaped(db);
  std::ofstream f(file);
  if (!f) fail("RCX", 10, "cannot write %s", file.c_str());
  time_t now = time(nullptr);
  char date[64];
  strftime(date, sizeof date, "%H:%M:%S %A %B %d, %Y", localtime(&now));
  f << "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"" << db.design << "\"\n*DATE \"" << date << "\"\n*VENDOR \"HuePnR\"\n*PROGRAM \"huepnr\"\n*VERSION \"1.0\"\n"
    << "*DESIGN_FLOW \"PIN_CAP NONE\" \"NAME_SCOPE LOCAL\"\n*DIVIDER /\n*DELIMITER :\n*BUS_DELIMITER []\n*T_UNIT 1 NS\n*C_UNIT 1 PF\n*R_UNIT 1 KOHM\n*L_UNIT 1 HENRY\n\n*NAME_MAP\n";
  std::vector<int> nid(db.nets.size(), 0), iid(db.insts.size(), 0);
  int k = 0, nets = 0;
  for (size_t n = 0; n < db.nets.size(); n++) if (!db.nets[n].dead && x.valid((int)n)) { nid[n] = ++k; f << '*' << k << ' ' << escaped(db.nets[n].name) << '\n'; }
  for (size_t i = 0; i < db.insts.size(); i++) if (!db.insts[i].dead) { iid[i] = ++k; f << '*' << k << ' ' << escaped(db.insts[i].name) << '\n'; }
  f << "\n*PORTS\n";
  for (auto& p : db.ports) if (!p.dead && !isPG(p.use)) f << escaped(p.name) << ' ' << (p.dir == PinDir::INPUT ? 'I' : p.dir == PinDir::OUTPUT ? 'O' : 'B') << '\n';
  f << '\n';
  char b[160];
  for (size_t n = 0; n < db.nets.size(); n++) {
    if (nid[n] == 0) continue;
    RcTree t;
    if (!x.tree((int)n, t)) continue;
    nets++;
    const Net& N = db.nets[n];
    // Nodes with a pin carry the name of the pin.
    std::vector<std::string> name(t.parent.size());
    std::vector<std::pair<std::string, int>> more;  // further pins on one node
    for (size_t i = 0; i < N.pins.size(); i++) {
      const Pin& P = db.pins[N.pins[i]];
      std::string s = P.inst < 0 ? escaped(db.ports[P.term].name) : '*' + std::to_string(iid[P.inst]) + ':' + db.macOf(P.inst).terms[P.term].name;
      if (name[t.pinNode[i]].empty()) name[t.pinNode[i]] = s; else more.emplace_back(s, t.pinNode[i]);
    }
    int in = 0;
    for (auto& s : name) if (s.empty()) s = '*' + std::to_string(nid[n]) + ':' + std::to_string(++in);
    snprintf(b, sizeof b, "*D_NET *%d %.6g\n*CONN\n", nid[n], t.wireCap());
    f << b;
    for (int p : N.pins) {
      const Pin& P = db.pins[p];
      PinDir d = db.pinDir(p);
      if (P.inst < 0) f << "*P " << escaped(db.ports[P.term].name) << ' ' << (d == PinDir::OUTPUT ? 'I' : d == PinDir::INPUT ? 'O' : 'B') << '\n';
      else f << "*I *" << iid[P.inst] << ':' << db.macOf(P.inst).terms[P.term].name << ' ' << (d == PinDir::OUTPUT ? 'O' : d == PinDir::INPUT ? 'I' : 'B') << " *D " << db.macOf(P.inst).name << '\n';
    }
    f << "*CAP\n";
    int c = 0;
    for (size_t i = 0; i < t.c.size(); i++) if (t.c[i] > 0) { snprintf(b, sizeof b, " %.6g\n", t.c[i]); f << ++c << ' ' << name[i] << b; }
    f << "*RES\n";
    c = 0;
    for (size_t i = 0; i < t.parent.size(); i++) if (t.parent[i] >= 0) { snprintf(b, sizeof b, " %.6g\n", std::max(1e-6f, t.r[i])); f << ++c << ' ' << name[t.parent[i]] << ' ' << name[i] << b; }
    for (auto& m : more) f << ++c << ' ' << name[m.second] << ' ' << m.first << " 1e-06\n";
    f << "*END\n\n";
  }
  if (!f) fail("RCX", 11, "writing %s failed", file.c_str());
  info("RCX", 12, "wrote %d nets to %s", nets, file.c_str());
}

int readSpef(const Db& db, const std::string& file, std::vector<std::pair<int, RcTree>>& out) {
  std::string text = readFile(file);
  size_t pos = 0;
  int line = 1;
  // Tokens are cut at white space; the caller sees line breaks through "fresh".
  bool fresh = true;
  auto next = [&](std::string& w) {
    fresh = false;
    for (;;) {
      while (pos < text.size() && isspace((unsigned char)text[pos])) { if (text[pos] == '\n') { line++; fresh = true; } pos++; }
      if (pos + 1 < text.size() && text[pos] == '/' && text[pos + 1] == '/') { while (pos < text.size() && text[pos] != '\n') pos++; continue; }
      break;
    }
    if (pos >= text.size()) return false;
    size_t b = pos;
    if (text[pos] == '"') { pos++; while (pos < text.size() && text[pos] != '"') pos++; pos++; }
    else while (pos < text.size() && !isspace((unsigned char)text[pos])) pos++;
    w = text.substr(b, pos - b);
    return true;
  };
  std::unordered_map<std::string, std::string> map;
  char delim = ':';
  double cu = 1, ru = 1e-3;  // to pF and kOhm
  auto unit = [&](const std::string& n, const std::string& u) {
    double v = atof(n.c_str());
    std::string s;
    for (char c : u) s += (char)toupper((unsigned char)c);
    if (s == "FF") return v * 1e-3;
    if (s == "PF") return v;
    if (s == "UF") return v * 1e6;
    if (s == "OHM") return v * 1e-3;
    if (s == "KOHM") return v;
    fail("RCX", 13, "%s: unknown unit %s", file.c_str(), u.c_str());
  };
  auto plain = [](const std::string& s) { std::string r; for (size_t i = 0; i < s.size(); i++) { if (s[i] == '\\' && i + 1 < s.size()) i++; r += s[i]; } return r; };
  auto full = [&](const std::string& s) {  // resolves *12 and *12:A
    if (s.empty() || s[0] != '*') return plain(s);
    size_t k = s.find(delim);
    auto it = map.find(s.substr(0, k));
    std::string h = it == map.end() ? s.substr(0, k) : it->second;
    return k == std::string::npos ? h : h + delim + s.substr(k + 1);
  };
  std::string w;
  bool more = next(w);
  int bad = 0;
  while (more) {
    if (w == "*C_UNIT" || w == "*R_UNIT") { bool c = w[1] == 'C'; std::string a, b; next(a); next(b); (c ? cu : ru) = unit(a, b); more = next(w); }
    else if (w == "*DELIMITER") { next(w); delim = w[0]; more = next(w); }
    else if (w == "*NAME_MAP") {
      while ((more = next(w)) && w[0] == '*' && w.size() > 1 && isdigit((unsigned char)w[1])) { std::string v; next(v); map[w] = plain(v); }
    } else if (w == "*D_NET") {
      std::string nn, tot;
      next(nn); next(tot);
      std::string name = full(nn);
      int net = db.findNet(name);
      if (net < 0) { bad++; while ((more = next(w)) && w != "*END") {} more = next(w); continue; }
      const Net& N = db.nets[net];
      std::unordered_map<std::string, int> id;
      std::vector<double> cap;
      std::vector<std::vector<std::pair<int, double>>> adj;
      auto node = [&](const std::string& s) { auto r = id.emplace(s, (int)cap.size()); if (r.second) { cap.push_back(0); adj.emplace_back(); } return r.first->second; };
      enum { CONN, CAP, RES, SKIP } sec = CONN;
      std::vector<std::string> row;
      auto flush = [&] {
        if (sec == CAP && row.size() == 3) cap[node(full(row[1]))] += atof(row[2].c_str()) * cu;
        else if (sec == CAP && row.size() == 4) {
          // A coupling capacitor; the end on this net is the first one that belongs to it.
          std::string a = full(row[1]), b = full(row[2]);
          bool mine = a.compare(0, name.size() + 1, name + delim) == 0 || id.count(a);
          cap[node(mine ? a : b)] += atof(row[3].c_str()) * cu;
        } else if (sec == RES && row.size() >= 4) {
          int a = node(full(row[1])), b = node(full(row[2]));
          double r = atof(row[3].c_str()) * ru;
          adj[a].push_back({b, r});
          adj[b].push_back({a, r});
        }
        row.clear();
      };
      while ((more = next(w))) {
        if (fresh) flush();
        if (w == "*END") break;
        if (w == "*CONN") sec = CONN;
        else if (w == "*CAP") sec = CAP;
        else if (w == "*RES") sec = RES;
        else if (w == "*INDUC") sec = SKIP;
        else if (fresh && sec == CONN) {
          if (w == "*I" || w == "*P" || w == "*N") { std::string p; next(p); node(full(p)); }
        } else if (sec == CAP || sec == RES) row.push_back(w);
      }
      more = next(w);
      // Pins are inst:term or a port name.
      size_t np = N.pins.size();
      std::vector<int> pn(np);
      int root = -1;
      for (size_t i = 0; i < np; i++) {
        const Pin& P = db.pins[N.pins[i]];
        std::string s = P.inst < 0 ? db.ports[P.term].name : db.insts[P.inst].name + delim + db.macOf(P.inst).terms[P.term].name;
        pn[i] = node(s);
        if (db.isDriver(N.pins[i]) && root < 0) root = pn[i];
      }
      if (np == 0) continue;
      if (root < 0) root = pn[0];
      RcTree t;
      std::vector<double> dist(cap.size(), 1e30), rp(cap.size(), 0);
      std::vector<int> par(cap.size(), -1), at(cap.size(), -1);
      using QE = std::pair<double, int>;
      std::priority_queue<QE, std::vector<QE>, std::greater<QE>> q;
      dist[root] = 0;
      q.emplace(0, root);
      while (!q.empty()) {
        auto [d, u] = q.top();
        q.pop();
        if (at[u] >= 0) continue;
        at[u] = t.addNode(par[u] < 0 ? -1 : at[par[u]], rp[u], cap[u]);
        for (auto& e : adj[u]) if (at[e.first] < 0 && d + e.second + 1e-9 < dist[e.first]) { dist[e.first] = d + e.second + 1e-9; par[e.first] = u; rp[e.first] = e.second; q.emplace(dist[e.first], e.first); }
      }
      for (size_t i = 0; i < cap.size(); i++) if (at[i] < 0) at[i] = t.addNode(0, 0, cap[i]);
      t.pinNode.resize(np);
      for (size_t i = 0; i < np; i++) t.pinNode[i] = at[pn[i]];
      out.emplace_back(net, std::move(t));
    } else more = next(w);
  }
  if (bad) warn("RCX", 14, "%d nets of %s are not in the design", bad, file.c_str());
  info("RCX", 15, "read %zu nets from %s", out.size(), file.c_str());
  return (int)out.size();
}

}  // namespace hue

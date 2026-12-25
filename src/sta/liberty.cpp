#include "sta/liberty.h"

#include <cmath>
#include <cstring>

#include "util/log.h"

namespace hue {

double LibTable::eval(double a, double b) const {
  if (v.empty()) return 0;
  size_t nx = x.size(), ny = y.size();
  if (nx <= 1 && ny <= 1) return v[0];
  auto seg = [](const std::vector<float>& g, double q) {
    size_t lo = 0, hi = g.size() - 2;
    while (lo < hi) {
      size_t m = (lo + hi + 1) / 2;
      if (g[m] <= q) lo = m; else hi = m - 1;
    }
    return lo;
  };
  if (ny <= 1) {
    size_t i = seg(x, a);
    double t = (a - x[i]) / (x[i + 1] - x[i]);
    return v[i] + t * (v[i + 1] - v[i]);
  }
  if (nx <= 1) {
    size_t j = seg(y, b);
    double u = (b - y[j]) / (y[j + 1] - y[j]);
    return v[j] + u * (v[j + 1] - v[j]);
  }
  size_t i = seg(x, a), j = seg(y, b);
  double t = (a - x[i]) / (x[i + 1] - x[i]);
  double u = (b - y[j]) / (y[j + 1] - y[j]);
  double v00 = v[i * ny + j], v01 = v[i * ny + j + 1], v10 = v[(i + 1) * ny + j], v11 = v[(i + 1) * ny + j + 1];
  return (1 - t) * ((1 - u) * v00 + u * v01) + t * ((1 - u) * v10 + u * v11);
}
double LibTable::maxValue() const {
  double m = 0;
  for (float f : v) m = std::max(m, (double)f);
  return m;
}

int LibFunc::eval(const std::vector<int8_t>& port) const {
  int8_t val[64];
  if (nodes.empty() || nodes.size() > 64) return 2;
  for (size_t i = 0; i < nodes.size(); i++) {
    const Node& n = nodes[i];
    int r = 2;
    switch (n.op) {
      case VAR: r = port[n.a]; break;
      case ZERO: r = 0; break;
      case ONE: r = 1; break;
      case NOT: r = val[n.a] == 2 ? 2 : !val[n.a]; break;
      case AND: r = (val[n.a] == 0 || val[n.b] == 0) ? 0 : (val[n.a] == 2 || val[n.b] == 2) ? 2 : 1; break;
      case OR: r = (val[n.a] == 1 || val[n.b] == 1) ? 1 : (val[n.a] == 2 || val[n.b] == 2) ? 2 : 0; break;
      case XOR: r = (val[n.a] == 2 || val[n.b] == 2) ? 2 : (val[n.a] ^ val[n.b]); break;
    }
    val[i] = (int8_t)r;
  }
  return val[nodes.size() - 1];
}
void LibFunc::vars(std::vector<int>& out) const {
  for (auto& n : nodes)
    if (n.op == VAR && std::find(out.begin(), out.end(), n.a) == out.end()) out.push_back(n.a);
}

namespace {

// Recursive descent parser for Liberty boolean expressions.
struct FuncParser {
  const char* p;
  const LibCell& c;
  LibFunc& f;
  bool ok = true;
  FuncParser(const std::string& s, const LibCell& c_, LibFunc& f_) : p(s.c_str()), c(c_), f(f_) {}
  void ws() { while (*p && isspace((unsigned char)*p)) p++; }
  int add(LibFunc::Op op, int a = -1, int b = -1) {
    LibFunc::Node n;
    n.op = op; n.a = a; n.b = b;
    f.nodes.push_back(n);
    return (int)f.nodes.size() - 1;
  }
  int parseOr() {
    int a = parseXor();
    for (;;) {
      ws();
      if (*p == '+' || *p == '|') { p++; int b = parseXor(); a = add(LibFunc::OR, a, b); }
      else return a;
    }
  }
  int parseXor() {
    int a = parseAnd();
    for (;;) {
      ws();
      if (*p == '^') { p++; int b = parseAnd(); a = add(LibFunc::XOR, a, b); }
      else return a;
    }
  }
  int parseAnd() {
    int a = parseUnary();
    for (;;) {
      ws();
      if (*p == '*' || *p == '&') { p++; int b = parseUnary(); a = add(LibFunc::AND, a, b); }
      else if (*p == '(' || *p == '!' || isalnum((unsigned char)*p) || *p == '_') { int b = parseUnary(); a = add(LibFunc::AND, a, b); }
      else return a;
    }
  }
  int parseUnary() {
    ws();
    int r;
    if (*p == '!') { p++; r = add(LibFunc::NOT, parseUnary()); return r; }
    if (*p == '(') {
      p++;
      r = parseOr();
      ws();
      if (*p == ')') p++; else ok = false;
    } else if (isalnum((unsigned char)*p) || *p == '_') {
      const char* s = p;
      while (isalnum((unsigned char)*p) || *p == '_' || *p == '[' || *p == ']') p++;
      std::string n(s, p - s);
      if (n == "0") r = add(LibFunc::ZERO);
      else if (n == "1") r = add(LibFunc::ONE);
      else {
        int port = c.findPort(n);
        if (port < 0) { ok = false; port = 0; }
        r = add(LibFunc::VAR, port);
      }
    } else { ok = false; if (*p) p++; return add(LibFunc::ZERO); }
    ws();
    while (*p == '\'') { p++; r = add(LibFunc::NOT, r); ws(); }
    return r;
  }
};

struct LGroup {
  std::string name;
  std::vector<std::string> args;
  std::vector<std::pair<std::string, std::string>> attrs;                    // simple
  std::vector<std::pair<std::string, std::vector<std::string>>> complex;    // name(args);
  std::vector<LGroup> kids;
  const std::string* attr(const char* n) const {
    for (auto& a : attrs) if (a.first == n) return &a.second;
    return nullptr;
  }
  const std::vector<std::string>* cplx(const char* n) const {
    for (auto& a : complex) if (a.first == n) return &a.second;
    return nullptr;
  }
};

class LibParser {
 public:
  LibParser(const std::string& file) : file_(file), buf_(readFile(file)) {
    p_ = buf_.data();
    e_ = p_ + buf_.size();
    lib_.reset(new Library());
    lib_->file = file;
  }
  std::unique_ptr<Library> run() {
    ws();
    std::string n = word();
    if (n != "library") err("the file does not start with a library group");
    std::vector<std::string> a;
    args(a);
    lib_->name = a.empty() ? "lib" : a[0];
    ws();
    if (*p_ != '{') err("expected {");
    p_++;
    body();
    return std::move(lib_);
  }

 private:
  [[noreturn]] void err(const std::string& m) {
    int line = 1;
    for (const char* q = buf_.data(); q < p_; q++) line += *q == '\n';
    throw Error(strf("[ERROR LIB-0001] %s:%d: %s", file_.c_str(), line, m.c_str()));
  }
  void ws() {
    for (;;) {
      while (p_ < e_ && (isspace((unsigned char)*p_) || *p_ == '\\')) p_++;
      if (p_ + 1 < e_ && p_[0] == '/' && p_[1] == '*') {
        const char* q = (const char*)memmem(p_, e_ - p_, "*/", 2);
        p_ = q ? q + 2 : e_;
        continue;
      }
      if (p_ + 1 < e_ && p_[0] == '/' && p_[1] == '/') { while (p_ < e_ && *p_ != '\n') p_++; continue; }
      return;
    }
  }
  std::string word() {
    ws();
    if (p_ < e_ && *p_ == '"') {
      const char* s = ++p_;
      while (p_ < e_ && *p_ != '"') p_++;
      std::string r(s, p_ - s);
      p_++;
      return r;
    }
    const char* s = p_;
    while (p_ < e_ && !isspace((unsigned char)*p_) && !strchr("(){}:;,\"", *p_)) p_++;
    return std::string(s, p_ - s);
  }
  void args(std::vector<std::string>& a) {
    ws();
    if (*p_ != '(') err("expected (");
    p_++;
    for (;;) {
      ws();
      if (p_ >= e_) err("unexpected end of file");
      if (*p_ == ')') { p_++; return; }
      if (*p_ == ',') { p_++; continue; }
      const char* s = p_;
      std::string w = word();
      if (p_ == s) { p_++; continue; }
      a.push_back(std::move(w));
    }
  }
  void skipGroup() {  // at '{'
    int d = 0;
    while (p_ < e_) {
      char c = *p_;
      if (c == '"') { p_++; while (p_ < e_ && *p_ != '"') p_++; }
      else if (c == '{') d++;
      else if (c == '}') { if (--d == 0) { p_++; return; } }
      p_++;
    }
  }
  static bool ignored(const std::string& n) {
    return n.compare(0, 4, "ccsn") == 0 || n.compare(0, 14, "output_current") == 0 || n.compare(0, 8, "receiver") == 0 ||
           n == "wire_load" || n == "wire_load_selection" || n == "wire_load_table" || n == "normalized_driver_waveform" ||
           n == "noise_lut_template" || n == "dc_current_template" || n == "input_ccb" || n == "output_ccb" ||
           n.compare(0, 6, "ocv_ta") == 0 || n.compare(0, 9, "ocv_sigma") == 0 || n == "sdf_cond" || n == "test_cell";
  }
  // Reads one statement; returns false at the closing brace.
  // For a group, positions after '{' and sets isGroup.
  bool stmt(std::string& name, std::vector<std::string>& a, std::string& val, int& kind) {
    for (;;) {
      ws();
      if (p_ >= e_) return false;
      if (*p_ == '}') { p_++; return false; }
      if (*p_ == ';') { p_++; continue; }
      break;
    }
    name = word();
    if (name.empty()) err(std::string("unexpected character '") + *p_ + "'");
    ws();
    if (*p_ == ':') {
      p_++;
      ws();
      if (*p_ == '"') val = word();
      else {
        const char* s = p_;
        while (p_ < e_ && *p_ != ';' && *p_ != '\n' && *p_ != '}') p_++;
        const char* q = p_;
        while (q > s && isspace((unsigned char)q[-1])) q--;
        val.assign(s, q - s);
      }
      kind = 0;
      return true;
    }
    if (*p_ == '(') {
      a.clear();
      args(a);
      ws();
      if (p_ < e_ && *p_ == '{') { p_++; kind = 2; }
      else kind = 1;
      return true;
    }
    err("cannot parse statement '" + name + "'");
  }
  void group(LGroup& g) {
    std::string n, v;
    std::vector<std::string> a;
    int k;
    while (stmt(n, a, v, k)) {
      if (k == 0) g.attrs.emplace_back(n, v);
      else if (k == 1) g.complex.emplace_back(n, a);
      else if (ignored(n)) { p_--; skipGroup(); }
      else {
        g.kids.emplace_back();
        g.kids.back().name = n;
        g.kids.back().args = a;
        group(g.kids.back());
      }
    }
  }

  static double unit(const std::string& s, const char* base) {
    // "1ns", "1ps", "10ps", "1kohm" -> value in base SI units
    char* e;
    double v = strtod(s.c_str(), &e);
    if (e == s.c_str()) v = 1;
    while (*e == ' ') e++;
    std::string u;
    for (; *e; e++) u += (char)tolower(*e);
    size_t bl = strlen(base);
    std::string pre;
    if (u.size() >= bl && u.compare(u.size() - bl, bl, base) == 0) pre = u.substr(0, u.size() - bl);
    double m = 1;
    if (pre == "m") m = 1e-3; else if (pre == "u") m = 1e-6; else if (pre == "n") m = 1e-9;
    else if (pre == "p") m = 1e-12; else if (pre == "f") m = 1e-15; else if (pre == "k") m = 1e3; else if (pre == "meg") m = 1e6;
    return v * m;
  }

  void body() {
    std::string n, v;
    std::vector<std::string> a;
    int k;
    Library& L = *lib_;
    while (stmt(n, a, v, k)) {
      if (k == 0) {
        double x = atof(v.c_str());
        if (n == "time_unit") L.timeUnit = unit(v, "s") / 1e-9;
        else if (n == "voltage_unit") L.voltUnit = unit(v, "v");
        else if (n == "current_unit") L.currUnit = unit(v, "a") / 1e-3;
        else if (n == "leakage_power_unit") L.powerUnit = unit(v, "w") / 1e-3;
        else if (n == "pulling_resistance_unit") L.resUnit = unit(v, "ohm") / 1e3;
        else if (n == "nom_voltage") L.voltage = x;
        else if (n == "input_threshold_pct_rise") L.inThr[RISE] = x / 100;
        else if (n == "input_threshold_pct_fall") L.inThr[FALL] = x / 100;
        else if (n == "output_threshold_pct_rise") L.outThr[RISE] = x / 100;
        else if (n == "output_threshold_pct_fall") L.outThr[FALL] = x / 100;
        else if (n == "slew_lower_threshold_pct_rise") L.slewLo[RISE] = x / 100;
        else if (n == "slew_lower_threshold_pct_fall") L.slewLo[FALL] = x / 100;
        else if (n == "slew_upper_threshold_pct_rise") L.slewHi[RISE] = x / 100;
        else if (n == "slew_upper_threshold_pct_fall") L.slewHi[FALL] = x / 100;
        else if (n == "slew_derate_from_library") L.slewDerate = x;
        else if (n == "default_max_transition") L.defMaxTran = x;
        else if (n == "default_max_capacitance") L.defMaxCap = x;
        else if (n == "default_max_fanout") L.defMaxFanout = x;
        else if (n == "default_input_pin_cap") L.defInCap = x;
        else if (n == "default_fanout_load") L.defFanoutLoad = x;
      } else if (k == 1) {
        if (n == "capacitive_load_unit" && a.size() >= 2) {
          std::string u;
          for (char c : a[1]) u += (char)tolower(c);
          L.capUnit = atof(a[0].c_str()) * (u == "ff" ? 1e-3 : 1.0);
        }
      } else if (n == "lu_table_template" || n == "power_lut_template") {
        LGroup g;
        group(g);
        Tmpl t;
        if (auto* s = g.attr("variable_1")) t.var[0] = *s;
        if (auto* s = g.attr("variable_2")) t.var[1] = *s;
        for (int i = 0; i < 2; i++)
          if (auto* s = g.cplx(i ? "index_2" : "index_1")) nums(*s, t.idx[i]);
        tmpl_[a.empty() ? "" : a[0]] = t;
      } else if (n == "cell") {
        LGroup g;
        g.name = n;
        g.args = a;
        group(g);
        cell(g);
      } else if (n == "type") {
        LGroup g;
        group(g);
        BusType b;
        if (auto* s = g.attr("bit_from")) b.from = atoi(s->c_str());
        if (auto* s = g.attr("bit_to")) b.to = atoi(s->c_str());
        types_[a.empty() ? "" : a[0]] = b;
      } else { p_--; skipGroup(); }
    }
  }

  struct Tmpl { std::string var[2]; std::vector<float> idx[2]; };
  struct BusType { int from = 0, to = 0; };

  static void nums(const std::vector<std::string>& a, std::vector<float>& o) {
    o.clear();
    for (auto& s : a) {
      const char* p = s.c_str();
      while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == ',' || *p == '\\')) p++;
        if (!*p) break;
        char* e;
        float f = strtof(p, &e);
        if (e == p) { p++; continue; }
        o.push_back(f);
        p = e;
      }
    }
  }

  // kind: 0 delay/slew, 1 constraint, 2 energy
  void table(const LGroup& g, LibTable& t, int kind) {
    Tmpl tm;
    if (!g.args.empty()) {
      auto it = tmpl_.find(g.args[0]);
      if (it != tmpl_.end()) tm = it->second;
    }
    if (auto* s = g.cplx("index_1")) nums(*s, tm.idx[0]);
    if (auto* s = g.cplx("index_2")) nums(*s, tm.idx[1]);
    std::vector<float> v;
    if (auto* s = g.cplx("values")) nums(*s, v);
    if (v.empty()) return;
    const Library& L = *lib_;
    auto isLoad = [](const std::string& s) { return s.find("capacitance") != std::string::npos; };
    // Normalised axes: x = input (related) transition, y = load or constrained transition.
    int xi = 0, yi = 1;
    if (kind == 1) { if (tm.var[0] == "constrained_pin_transition" || tm.var[1] == "related_pin_transition") { xi = 1; yi = 0; } }
    else if (isLoad(tm.var[0])) { xi = 1; yi = 0; }
    size_t n0 = std::max<size_t>(1, tm.idx[0].size()), n1 = std::max<size_t>(1, tm.idx[1].size());
    if (v.size() == 1) { n0 = n1 = 1; tm.idx[0].clear(); tm.idx[1].clear(); }
    if (v.size() != n0 * n1) {
      if (v.size() == n0) { n1 = 1; tm.idx[1].clear(); }
      else err(strf("table in group %s has %zu values for %zux%zu indices", g.name.c_str(), v.size(), n0, n1));
    }
    double vs = kind == 2 ? L.voltUnit * L.voltUnit * L.capUnit : L.timeUnit;  // pF*V^2 = pJ
    t.x = tm.idx[xi];
    t.y = tm.idx[yi];
    size_t nx = std::max<size_t>(1, t.x.size()), ny = std::max<size_t>(1, t.y.size());
    t.v.resize(v.size());
    for (size_t i = 0; i < nx; i++)
      for (size_t j = 0; j < ny; j++) {
        size_t src = xi == 0 ? i * ny + j : j * nx + i;
        t.v[i * ny + j] = (float)(v[src] * vs);
      }
    for (auto& f : t.x) f = (float)(f * L.timeUnit);
    for (auto& f : t.y) f = (float)(f * (kind == 1 ? L.timeUnit : L.capUnit));
  }

  static ArcType arcType(const std::string& s) {
    static const std::unordered_map<std::string, ArcType> m = {
        {"combinational", ArcType::COMB}, {"combinational_rise", ArcType::COMB_RISE}, {"combinational_fall", ArcType::COMB_FALL},
        {"three_state_enable", ArcType::TRI_ENABLE}, {"three_state_enable_rise", ArcType::TRI_ENABLE}, {"three_state_enable_fall", ArcType::TRI_ENABLE},
        {"three_state_disable", ArcType::TRI_DISABLE}, {"three_state_disable_rise", ArcType::TRI_DISABLE}, {"three_state_disable_fall", ArcType::TRI_DISABLE},
        {"rising_edge", ArcType::CLKQ_RISE}, {"falling_edge", ArcType::CLKQ_FALL}, {"preset", ArcType::PRESET}, {"clear", ArcType::CLEAR},
        {"setup_rising", ArcType::SETUP_RISE}, {"setup_falling", ArcType::SETUP_FALL}, {"hold_rising", ArcType::HOLD_RISE}, {"hold_falling", ArcType::HOLD_FALL},
        {"recovery_rising", ArcType::RECOVERY_RISE}, {"recovery_falling", ArcType::RECOVERY_FALL}, {"removal_rising", ArcType::REMOVAL_RISE}, {"removal_falling", ArcType::REMOVAL_FALL},
        {"min_pulse_width", ArcType::MIN_PULSE}, {"minimum_period", ArcType::MIN_PERIOD}};
    auto it = m.find(s);
    return it == m.end() ? ArcType::OTHER : it->second;
  }

  void pinAttrs(const LGroup& g, LibPort& p) {
    const Library& L = *lib_;
    for (auto& a : g.attrs) {
      const std::string& n = a.first;
      const std::string& v = a.second;
      double x = atof(v.c_str());
      if (n == "direction") p.dir = v == "input" ? PinDir::INPUT : v == "output" ? PinDir::OUTPUT : v == "internal" ? PinDir::FEEDTHRU : PinDir::INOUT;
      else if (n == "capacitance") p.cap[0] = p.cap[1] = p.capAvg = x * L.capUnit;
      else if (n == "max_capacitance") p.maxCap = x * L.capUnit;
      else if (n == "max_transition") p.maxTran = x * L.timeUnit;
      else if (n == "max_fanout") p.maxFanout = x;
      else if (n == "fanout_load") p.fanoutLoad = x;
      else if (n == "clock") p.isClock = v == "true";
      else if (n == "function") p.funcStr = v;
      else if (n == "min_pulse_width_high") p.mpw[0] = x * L.timeUnit;
      else if (n == "min_pulse_width_low") p.mpw[1] = x * L.timeUnit;
      else if (n == "clock_gate_clock_pin") p.clockGateClock = v == "true";
      else if (n == "clock_gate_enable_pin") p.clockGateEnable = v == "true";
      else if (n == "clock_gate_out_pin") p.clockGateOut = v == "true";
    }
    for (auto& a : g.attrs) {
      if (a.first == "rise_capacitance") p.cap[RISE] = atof(a.second.c_str()) * L.capUnit;
      if (a.first == "fall_capacitance") p.cap[FALL] = atof(a.second.c_str()) * L.capUnit;
    }
    if (p.capAvg == 0) p.capAvg = (p.cap[0] + p.cap[1]) / 2;
  }

  void pinGroup(LibCell& c, const LGroup& g, const std::string& bus, const LibPort* proto) {
    for (auto& nm : g.args) {
      std::vector<std::string> names;
      // "A[3:0]" inside a bus group.
      size_t l = nm.find('['), col = nm.find(':');
      if (l != std::string::npos && col != std::string::npos) {
        int a = atoi(nm.c_str() + l + 1), b = atoi(nm.c_str() + col + 1);
        for (int i = a;; i += a >= b ? -1 : 1) { names.push_back(nm.substr(0, l) + "[" + std::to_string(i) + "]"); if (i == b) break; }
      } else names.push_back(nm);
      for (auto& n : names) {
        int id = c.findPort(n);
        if (id < 0) {
          id = (int)c.ports.size();
          c.ports.emplace_back();
          if (proto) c.ports[id] = *proto;
          c.ports[id].name = n;
          c.portIdx[n] = id;
        }
        pinAttrs(g, c.ports[id]);
        pend_.push_back({id, &g, bus});
      }
    }
  }

  void cell(const LGroup& g) {
    std::unique_ptr<LibCell> cp(new LibCell());
    LibCell& c = *cp;
    c.name = g.args.empty() ? "" : g.args[0];
    const Library& L = *lib_;
    pend_.clear();
    double leakSum = 0;
    int leakN = 0;
    bool hasCellLeak = false;
    for (auto& a : g.attrs) {
      if (a.first == "area") c.area = atof(a.second.c_str());
      else if (a.first == "cell_leakage_power") { c.leakage = atof(a.second.c_str()) * L.powerUnit; hasCellLeak = true; }
      else if (a.first == "dont_use") c.dontUse = a.second == "true";
      else if (a.first == "cell_footprint") c.footprint = a.second;
      else if (a.first == "clock_gating_integrated_cell") c.isICG = true;
      else if (a.first == "is_macro_cell" || a.first == "is_memory_cell") c.isMacro = a.second == "true";
    }
    for (auto& k : g.kids) {
      if (k.name == "pin") pinGroup(c, k, "", nullptr);
      else if (k.name == "bus") {
        LibPort proto;
        pinAttrs(k, proto);
        BusType bt;
        if (auto* s = k.attr("bus_type")) { auto it = types_.find(*s); if (it != types_.end()) bt = it->second; }
        std::string b = k.args.empty() ? "" : k.args[0];
        for (int i = bt.from;; i += bt.from >= bt.to ? -1 : 1) {
          std::string n = b + "[" + std::to_string(i) + "]";
          int id = (int)c.ports.size();
          c.ports.push_back(proto);
          c.ports[id].name = n;
          c.portIdx[n] = id;
          pend_.push_back({id, &k, b});
          if (i == bt.to) break;
        }
        for (auto& q : k.kids) if (q.name == "pin") pinGroup(c, q, b, &proto);
      } else if (k.name == "ff" || k.name == "ff_bank") {
        c.isFF = true;
        if (auto* s = k.attr("clocked_on")) c.clockedOn = *s;
        if (auto* s = k.attr("next_state")) c.nextState = *s;
      } else if (k.name == "latch" || k.name == "latch_bank") {
        c.isLatch = true;
        if (auto* s = k.attr("enable")) c.clockedOn = *s;
        if (auto* s = k.attr("data_in")) c.nextState = *s;
      } else if (k.name == "leakage_power") {
        if (auto* s = k.attr("value")) { leakSum += atof(s->c_str()); leakN++; }
      } else if (k.name == "memory") {
        c.isMacro = true;
      } else if (k.name == "pg_pin") {
        for (auto& n : k.args) {
          int id = (int)c.ports.size();
          c.ports.emplace_back();
          c.ports[id].name = n;
          c.ports[id].isPG = true;
          c.ports[id].dir = PinDir::INOUT;
          c.portIdx[n] = id;
        }
      }
    }
    if (!hasCellLeak && leakN) c.leakage = leakSum / leakN * L.powerUnit;
    for (auto& p : c.ports)
      if (!p.funcStr.empty() && !parseLibFunc(p.funcStr, c, p.func)) p.func.nodes.clear();
    for (auto& pd : pend_) timingOf(c, pd.port, *pd.g, pd.bus);
    // A black box with setup and hold times.
    if (!c.isSeq() && !c.isICG) for (auto& a : c.arcs) c.isMacro |= isCheckArc(a.type);
    lib_->byName[c.name] = &c;
    lib_->cells.push_back(std::move(cp));
  }

  struct Pend { int port; const LGroup* g; std::string bus; };
  std::vector<Pend> pend_;

  void relatedPorts(const LibCell& c, const std::string& s, int to, std::vector<int>& out) {
    for (auto& w : splitWs(s)) {
      int f = c.findPort(w);
      if (f >= 0) { out.push_back(f); continue; }
      // A bus: pair the bits when the widths agree, otherwise use every bit.
      std::string tb = c.ports[to].name;
      size_t l = tb.rfind('[');
      std::vector<int> bits;
      for (size_t i = 0; i < c.ports.size(); i++)
        if (c.ports[i].name.size() > w.size() && c.ports[i].name.compare(0, w.size(), w) == 0 && c.ports[i].name[w.size()] == '[') bits.push_back((int)i);
      if (l != std::string::npos) {
        int same = c.findPort(w + tb.substr(l));
        int wTo = 0;
        for (auto& p : c.ports) if (p.name.compare(0, l + 1, tb, 0, l + 1) == 0) wTo++;
        if (same >= 0 && wTo == (int)bits.size()) { out.push_back(same); continue; }
      }
      out.insert(out.end(), bits.begin(), bits.end());
    }
  }

  void timingOf(LibCell& c, int to, const LGroup& g, const std::string&) {
    for (auto& k : g.kids) {
      if (k.name == "timing") {
        const std::string* rel = k.attr("related_pin");
        const std::string* tt = k.attr("timing_type");
        ArcType type = tt ? arcType(*tt) : ArcType::COMB;
        if (type == ArcType::OTHER) continue;
        std::vector<int> from;
        if (rel) relatedPorts(c, *rel, to, from);
        LibArc a;
        a.to = to;
        a.type = type;
        const std::string* sn = k.attr("timing_sense");
        if (sn) a.sense = *sn == "positive_unate" ? Sense::POS : *sn == "negative_unate" ? Sense::NEG : Sense::NON;
        for (auto& t : k.kids) {
          if (t.name == "cell_rise") table(t, a.delay[RISE], 0);
          else if (t.name == "cell_fall") table(t, a.delay[FALL], 0);
          else if (t.name == "rise_transition") table(t, a.slew[RISE], 0);
          else if (t.name == "fall_transition") table(t, a.slew[FALL], 0);
          else if (t.name == "rise_constraint") table(t, a.delay[RISE], 1);
          else if (t.name == "fall_constraint") table(t, a.delay[FALL], 1);
        }
        if (a.delay[0].empty() && a.delay[1].empty()) continue;
        if (type == ArcType::MIN_PULSE) {
          for (int e = 0; e < 2; e++) c.ports[to].mpw[e] = std::max(c.ports[to].mpw[e], a.delay[e].empty() ? 0.0 : (double)a.delay[e].v[0]);
          continue;
        }
        for (int f : from) {
          a.from = f;
          if (!sn && type == ArcType::COMB && !c.ports[to].func.empty()) a.sense = senseOf(c, f, to);
          c.arcs.push_back(a);
        }
      } else if (k.name == "internal_power") {
        LibPower pw;
        pw.port = to;
        const std::string* rel = k.attr("related_pin");
        for (auto& t : k.kids) {
          if (t.name == "rise_power") table(t, pw.e[RISE], 2);
          else if (t.name == "fall_power") table(t, pw.e[FALL], 2);
          else if (t.name == "power") { table(t, pw.e[RISE], 2); pw.e[FALL] = pw.e[RISE]; }
        }
        if (pw.e[0].empty() && pw.e[1].empty()) continue;
        std::vector<int> from;
        if (rel) relatedPorts(c, *rel, to, from);
        if (from.empty()) c.power.push_back(pw);
        else for (int f : from) { pw.related = f; c.power.push_back(pw); }
      }
    }
  }

  static Sense senseOf(const LibCell& c, int in, int out) {
    std::vector<int> v;
    c.ports[out].func.vars(v);
    if (v.size() > 10) return Sense::NON;
    bool pos = false, neg = false;
    std::vector<int8_t> val(c.ports.size(), 0);
    std::vector<int> o;
    for (int x : v) if (x != in) o.push_back(x);
    for (int m = 0; m < (1 << o.size()); m++) {
      for (size_t i = 0; i < o.size(); i++) val[o[i]] = (m >> i) & 1;
      val[in] = 0;
      int a = c.ports[out].func.eval(val);
      val[in] = 1;
      int b = c.ports[out].func.eval(val);
      if (a == 0 && b == 1) pos = true;
      if (a == 1 && b == 0) neg = true;
    }
    return pos && !neg ? Sense::POS : neg && !pos ? Sense::NEG : Sense::NON;
  }

  std::string file_, buf_;
  const char *p_, *e_;
  std::unique_ptr<Library> lib_;
  std::unordered_map<std::string, Tmpl> tmpl_;
  std::unordered_map<std::string, BusType> types_;
};

std::string familyOf(const std::string& n) {
  // NAND2_X4 -> NAND2_X, sky130_fd_sc_hd__nand2_4 -> sky130_fd_sc_hd__nand2_, BUFx2_ASAP -> BUFx
  size_t e = n.size();
  size_t i = e;
  while (i > 0 && isdigit((unsigned char)n[i - 1])) i--;
  if (i < e && i > 0) return n.substr(0, i);
  return n;
}

void derive(Library& L) {
  for (auto& cp : L.cells) {
    LibCell& c = *cp;
    int nin = 0, nout = 0, in = -1, out = -1;
    for (size_t i = 0; i < c.ports.size(); i++) {
      if (c.ports[i].isPG) continue;
      if (c.ports[i].dir == PinDir::INPUT) { nin++; in = (int)i; }
      if (c.ports[i].dir == PinDir::OUTPUT) { nout++; out = (int)i; }
      LibPort& p = c.ports[i];
      if (p.dir == PinDir::OUTPUT) {
        if (p.maxTran == 0 && L.defMaxTran > 0) p.maxTran = L.defMaxTran * L.timeUnit;
        if (p.maxCap == 0 && L.defMaxCap > 0) p.maxCap = L.defMaxCap * L.capUnit;
        if (p.maxFanout == 0) p.maxFanout = L.defMaxFanout;
      } else if (p.maxTran == 0 && L.defMaxTran > 0) p.maxTran = L.defMaxTran * L.timeUnit;
    }
    if (nin == 1 && nout == 1 && !c.isSeq() && !c.ports[out].func.empty()) {
      std::vector<int8_t> v(c.ports.size(), 0);
      int a = c.ports[out].func.eval(v);
      v[in] = 1;
      int b = c.ports[out].func.eval(v);
      if (a == 0 && b == 1) c.isBuf = true;
      if (a == 1 && b == 0) c.isInv = true;
      if (c.isBuf || c.isInv) { c.bufIn = in; c.bufOut = out; }
    }
    c.family = familyOf(c.name);
    // Interchangeability: same family name and same signal ports.
    std::vector<std::string> ps;
    for (auto& p : c.ports) if (!p.isPG && p.dir != PinDir::FEEDTHRU) ps.push_back(p.name + (p.dir == PinDir::INPUT ? "<" : ">") + p.funcStr);
    std::sort(ps.begin(), ps.end());
    c.eqKey = c.family;
    for (auto& s : ps) c.eqKey += "|" + s;
    // Drive resistance from the slope of the delay tables.
    double r = 0, d0 = 0;
    int k = 0;
    for (auto& a : c.arcs) {
      if (isCheckArc(a.type)) continue;
      for (int e = 0; e < 2; e++) {
        const LibTable& t = a.delay[e];
        if (t.y.size() < 2) continue;
        double s = t.x.empty() ? 0 : t.x[t.x.size() / 3];
        double y0 = t.y[0], y1 = t.y[t.y.size() - 1];
        r += (t.eval(s, y1) - t.eval(s, y0)) / (y1 - y0);
        d0 += t.eval(s, 0);
        k++;
      }
    }
    if (k) { c.driveRes = r / k; c.intrinsic = d0 / k; }
    c.arcsTo.assign(c.ports.size(), {});
    c.arcsFrom.assign(c.ports.size(), {});
    for (size_t a = 0; a < c.arcs.size(); a++) {
      c.arcsTo[c.arcs[a].to].push_back((int)a);
      c.arcsFrom[c.arcs[a].from].push_back((int)a);
    }
  }
}

}  // namespace

bool parseLibFunc(const std::string& s, const LibCell& c, LibFunc& f) {
  f.nodes.clear();
  FuncParser p(s, c, f);
  p.parseOr();
  p.ws();
  if (!p.ok || *p.p || f.nodes.size() > 64) { f.nodes.clear(); return false; }
  return true;
}

std::unique_ptr<Library> readLiberty(const std::string& file) {
  LibParser p(file);
  std::unique_ptr<Library> l = p.run();
  derive(*l);
  return l;
}

}  // namespace hue

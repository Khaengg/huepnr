// HuePnR - structural Verilog reader, hierarchy flattener and writer.
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "io/io.h"
#include "util/log.h"

namespace hue {
namespace {

constexpr int kOpen = -1, kZero = -2, kOne = -3;

struct VSig { int msb = 0, lsb = 0; bool bus = false; int base = 0; int width() const { return std::abs(msb - lsb) + 1; } };
struct VConn { std::string port; bool named = true; std::vector<int> bits; };  // msb first
struct VInst { std::string cell, name; std::vector<VConn> conns; };
struct VModule {
  std::string name;
  std::vector<std::string> portOrder;
  std::unordered_map<std::string, PinDir> portDir;
  std::unordered_map<std::string, VSig> sigs;
  std::vector<std::string> bitName;  // per local bit id
  std::vector<VInst> insts;
  std::vector<std::pair<int, int>> aliases;  // lhs, rhs bits
  std::vector<int> supply0, supply1;
};

std::map<std::string, VModule> g_mods;

struct VLexer {
  std::string buf, file;
  const char *p, *e;
  int line = 1;
  enum Kind { ID, NUM, SYM, END } kind = END;
  std::string tok;
  bool escaped = false;

  VLexer(std::string b, std::string f) : buf(std::move(b)), file(std::move(f)) {
    p = buf.data();
    e = p + buf.size();
    next();
  }
  [[noreturn]] void err(const std::string& m) { throw Error(strf("[ERROR VLG-0001] %s:%d: %s", file.c_str(), line, m.c_str())); }
  void skip() {
    for (;;) {
      while (p < e && isspace((unsigned char)*p)) { if (*p == '\n') line++; p++; }
      if (p + 1 < e && p[0] == '/' && p[1] == '/') { while (p < e && *p != '\n') p++; continue; }
      if (p + 1 < e && p[0] == '/' && p[1] == '*') {
        p += 2;
        while (p + 1 < e && !(p[0] == '*' && p[1] == '/')) { if (*p == '\n') line++; p++; }
        p += 2;
        continue;
      }
      if (p + 1 < e && p[0] == '(' && p[1] == '*' && !(p + 2 < e && p[2] == ')')) {  // attributes
        p += 2;
        while (p + 1 < e && !(p[0] == '*' && p[1] == ')')) { if (*p == '\n') line++; p++; }
        p += 2;
        continue;
      }
      if (p < e && *p == '`') { while (p < e && *p != '\n') p++; continue; }  // directives
      return;
    }
  }
  void next() {
    skip();
    escaped = false;
    if (p >= e) { kind = END; tok.clear(); return; }
    const char* s = p;
    if (*p == '\\') {
      s = ++p;
      while (p < e && !isspace((unsigned char)*p)) p++;
      tok.assign(s, p - s);
      kind = ID;
      escaped = true;
      return;
    }
    if (isalpha((unsigned char)*p) || *p == '_' || *p == '$') {
      while (p < e && (isalnum((unsigned char)*p) || *p == '_' || *p == '$')) p++;
      tok.assign(s, p - s);
      kind = ID;
      return;
    }
    if (isdigit((unsigned char)*p) || *p == '\'') {
      while (p < e && (isalnum((unsigned char)*p) || *p == '_' || *p == '\'' || *p == '?')) p++;
      tok.assign(s, p - s);
      // "4 'b0" is legal but rare; join it.
      const char* q = p;
      while (q < e && (*q == ' ' || *q == '\t')) q++;
      if (tok.find('\'') == std::string::npos && q < e && *q == '\'') {
        const char* s2 = q;
        p = q;
        while (p < e && (isalnum((unsigned char)*p) || *p == '_' || *p == '\'' || *p == '?')) p++;
        tok.append(s2, p - s2);
      }
      kind = NUM;
      return;
    }
    if (*p == '"') {
      p++;
      while (p < e && *p != '"') { if (*p == '\\') p++; p++; }
      p++;
      tok.assign(s, p - s);
      kind = NUM;
      return;
    }
    p++;
    tok.assign(s, 1);
    kind = SYM;
  }
  bool is(const char* s) const { return tok == s && !escaped; }
  bool accept(const char* s) { if (is(s)) { next(); return true; } return false; }
  void expect(const char* s) { if (!accept(s)) err(std::string("expected '") + s + "' but found '" + tok + "'"); }
  std::string id() {
    if (kind != ID) err("expected a name but found '" + tok + "'");
    std::string t = tok;
    next();
    return t;
  }
  int constInt() {
    bool neg = accept("-");
    if (kind != NUM) err("expected a constant but found '" + tok + "'");
    int v = atoi(tok.c_str());
    next();
    return neg ? -v : v;
  }
};

class VParser {
 public:
  explicit VParser(const std::string& file) : lx_(readFile(file), file) {}
  int run() {
    int n = 0;
    while (lx_.kind != VLexer::END) {
      if (lx_.accept("module") || lx_.accept("macromodule")) { module(); n++; }
      else lx_.next();
    }
    return n;
  }

 private:
  VLexer lx_;
  VModule* m_ = nullptr;

  void declare(const std::string& name, bool bus, int msb, int lsb) {
    auto it = m_->sigs.find(name);
    if (it != m_->sigs.end()) {
      // "output [3:0] a; wire [3:0] a;" - keep the first declaration.
      return;
    }
    VSig s;
    s.bus = bus; s.msb = msb; s.lsb = lsb;
    s.base = (int)m_->bitName.size();
    int w = s.width();
    int step = msb >= lsb ? -1 : 1;
    for (int k = 0, i = msb; k < w; k++, i += step)
      m_->bitName.push_back(bus ? name + "[" + std::to_string(i) + "]" : name);
    m_->sigs[name] = s;
  }
  bool range(int& msb, int& lsb) {
    if (!lx_.accept("[")) return false;
    msb = lx_.constInt();
    lx_.expect(":");
    lsb = lx_.constInt();
    lx_.expect("]");
    return true;
  }
  static bool dirOf(const std::string& s, PinDir& d) {
    if (s == "input") d = PinDir::INPUT;
    else if (s == "output") d = PinDir::OUTPUT;
    else if (s == "inout") d = PinDir::INOUT;
    else return false;
    return true;
  }
  void bitsOf(const std::string& name, std::vector<int>& out) {
    auto it = m_->sigs.find(name);
    if (it == m_->sigs.end()) { declare(name, false, 0, 0); it = m_->sigs.find(name); }
    for (int k = 0; k < it->second.width(); k++) out.push_back(it->second.base + k);
  }
  int bitAt(const std::string& name, int idx) {
    auto it = m_->sigs.find(name);
    if (it == m_->sigs.end() || !it->second.bus) lx_.err("bit select of undeclared bus " + name);
    const VSig& s = it->second;
    int k = s.msb >= s.lsb ? s.msb - idx : idx - s.msb;
    if (k < 0 || k >= s.width()) lx_.err(strf("index %d is outside %s[%d:%d]", idx, name.c_str(), s.msb, s.lsb));
    return s.base + k;
  }
  void constBits(const std::string& t, std::vector<int>& out) {
    size_t q = t.find('\'');
    std::string v;
    int w = 32;
    char base = 'd';
    if (q == std::string::npos) v = t;
    else {
      w = q == 0 ? 32 : atoi(t.substr(0, q).c_str());
      size_t i = q + 1;
      if (i < t.size() && (t[i] == 's' || t[i] == 'S')) i++;
      base = (char)tolower(t[i]);
      v = t.substr(i + 1);
    }
    std::string bits;
    std::string digits;
    for (char c : v) if (c != '_') digits += (char)tolower(c);
    if (base == 'b') bits = digits;
    else if (base == 'h' || base == 'o') {
      int nb = base == 'h' ? 4 : 3;
      for (char c : digits) {
        int x = isdigit((unsigned char)c) ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0);
        for (int b = nb - 1; b >= 0; b--) bits += (x >> b) & 1 ? '1' : '0';
      }
    } else {
      unsigned long long x = strtoull(digits.c_str(), nullptr, 10);
      for (int b = 63; b >= 0; b--) bits += (x >> b) & 1 ? '1' : '0';
    }
    while ((int)bits.size() < w) bits = "0" + bits;
    if ((int)bits.size() > w) bits = bits.substr(bits.size() - w);
    for (char c : bits) out.push_back(c == '1' ? kOne : kZero);
  }
  void expr(std::vector<int>& out) {
    if (lx_.accept("{")) {
      if (lx_.kind == VLexer::NUM && lx_.tok.find('\'') == std::string::npos) {  // {N{...}}
        int n = lx_.constInt();
        if (lx_.accept("{")) {
          std::vector<int> in;
          do expr(in); while (lx_.accept(","));
          lx_.expect("}");
          lx_.expect("}");
          for (int i = 0; i < n; i++) out.insert(out.end(), in.begin(), in.end());
          return;
        }
        lx_.err("unsized constant in concatenation");
      }
      do expr(out); while (lx_.accept(","));
      lx_.expect("}");
      return;
    }
    if (lx_.kind == VLexer::NUM) { constBits(lx_.tok, out); lx_.next(); return; }
    std::string n = lx_.id();
    if (lx_.accept("[")) {
      int a = lx_.constInt();
      if (lx_.accept(":")) {
        int b = lx_.constInt();
        int st = a >= b ? -1 : 1;
        for (int i = a;; i += st) { out.push_back(bitAt(n, i)); if (i == b) break; }
      } else out.push_back(bitAt(n, a));
      lx_.expect("]");
      return;
    }
    bitsOf(n, out);
  }
  void skipParens() {
    int d = 0;
    do {
      if (lx_.is("(")) d++;
      if (lx_.is(")")) d--;
      if (lx_.kind == VLexer::END) lx_.err("unbalanced parentheses");
      lx_.next();
    } while (d > 0);
  }

  void module() {
    std::string name = lx_.id();
    VModule& m = g_mods[name];
    m = VModule();
    m.name = name;
    m_ = &m;
    if (lx_.accept("#")) skipParens();
    if (lx_.accept("(")) {
      PinDir d = PinDir::INPUT;
      bool ansi = false, bus = false;
      int msb = 0, lsb = 0;
      while (!lx_.accept(")")) {
        if (lx_.accept(",")) continue;
        PinDir nd;
        if (dirOf(lx_.tok, nd)) {
          d = nd; ansi = true;
          lx_.next();
          while (lx_.is("wire") || lx_.is("reg") || lx_.is("logic") || lx_.is("signed")) lx_.next();
          bus = range(msb, lsb);
        }
        std::string p = lx_.id();
        m.portOrder.push_back(p);
        if (ansi) { m.portDir[p] = d; declare(p, bus, bus ? msb : 0, bus ? lsb : 0); }
      }
    }
    lx_.expect(";");
    while (!lx_.accept("endmodule")) {
      if (lx_.kind == VLexer::END) lx_.err("module " + name + " has no endmodule");
      PinDir d;
      if (dirOf(lx_.tok, d) && !lx_.escaped) {
        lx_.next();
        while (lx_.is("wire") || lx_.is("reg") || lx_.is("logic") || lx_.is("signed")) lx_.next();
        int a = 0, b = 0;
        bool bus = range(a, b);
        do { std::string p = lx_.id(); m.portDir[p] = d; declare(p, bus, a, b); } while (lx_.accept(","));
        lx_.expect(";");
      } else if (lx_.is("wire") || lx_.is("tri") || lx_.is("wand") || lx_.is("wor") || lx_.is("logic") || lx_.is("reg")) {
        lx_.next();
        lx_.accept("signed");
        int a = 0, b = 0;
        bool bus = range(a, b);
        do {
          std::string w = lx_.id();
          declare(w, bus, a, b);
          if (lx_.accept("=")) {
            std::vector<int> l, r;
            bitsOf(w, l);
            expr(r);
            assign(l, r);
          }
        } while (lx_.accept(","));
        lx_.expect(";");
      } else if (lx_.is("supply0") || lx_.is("supply1")) {
        bool one = lx_.is("supply1");
        lx_.next();
        int a = 0, b = 0;
        bool bus = range(a, b);
        do {
          std::string w = lx_.id();
          declare(w, bus, a, b);
          std::vector<int> l;
          bitsOf(w, l);
          for (int x : l) (one ? m.supply1 : m.supply0).push_back(x);
        } while (lx_.accept(","));
        lx_.expect(";");
      } else if (lx_.accept("assign")) {
        do {
          std::vector<int> l, r;
          expr(l);
          lx_.expect("=");
          expr(r);
          assign(l, r);
        } while (lx_.accept(","));
        lx_.expect(";");
      } else if (lx_.is("parameter") || lx_.is("localparam") || lx_.is("genvar") || lx_.is("integer")) {
        while (!lx_.accept(";")) lx_.next();
      } else if (lx_.is("specify")) {
        while (!lx_.accept("endspecify")) lx_.next();
      } else if (lx_.is("always") || lx_.is("initial") || lx_.is("function") || lx_.is("generate") || lx_.is("if")) {
        lx_.err("behavioural Verilog ('" + lx_.tok + "') in module " + name + "; synthesize the design first");
      } else instance();
    }
    m_ = nullptr;
  }
  void assign(std::vector<int>& l, std::vector<int>& r) {
    while (r.size() < l.size()) r.insert(r.begin(), kZero);
    size_t off = r.size() - l.size();
    for (size_t i = 0; i < l.size(); i++) m_->aliases.emplace_back(l[i], r[i + off]);
  }
  void instance() {
    std::string cell = lx_.id();
    if (lx_.accept("#")) { if (lx_.is("(")) skipParens(); else lx_.next(); }
    do {
      VInst in;
      in.cell = cell;
      in.name = lx_.id();
      if (lx_.is("[")) lx_.err("arrays of instances are not supported");
      lx_.expect("(");
      while (!lx_.accept(")")) {
        if (lx_.accept(",")) continue;
        VConn c;
        if (lx_.accept(".")) {
          c.port = lx_.id();
          lx_.expect("(");
          if (!lx_.is(")")) expr(c.bits);
          lx_.expect(")");
        } else {
          c.named = false;
          expr(c.bits);
        }
        in.conns.push_back(std::move(c));
      }
      m_->insts.push_back(std::move(in));
    } while (lx_.accept(","));
    lx_.expect(";");
  }
};

class Linker {
 public:
  explicit Linker(Db& db) : db_(db) {}
  void run(const std::string& top) {
    auto it = g_mods.find(top);
    if (it == g_mods.end()) fail("VLG", 10, "module %s was not found in the Verilog files read so far", top.c_str());
    const VModule& m = it->second;
    db_.clearDesign();
    db_.design = top;
    std::vector<int> map(m.bitName.size(), -100);
    // Ports first, so that their nets keep the port names.
    for (auto& p : m.portOrder) {
      auto d = m.portDir.find(p);
      auto s = m.sigs.find(p);
      if (d == m.portDir.end() || s == m.sigs.end()) fail("VLG", 11, "port %s of %s has no direction", p.c_str(), top.c_str());
      for (int k = 0; k < s->second.width(); k++) {
        int b = s->second.base + k;
        int n = newNet(m.bitName[b]);
        map[b] = n;
        int port = db_.addPort(m.bitName[b], d->second);
        db_.connect(db_.ports[port].pin, n);
        isPort_.resize(db_.nets.size(), 0);
        isPort_[n] = 1;
      }
    }
    expand(m, "", map);
    resolveAliases();
    for (size_t n = 0; n < db_.nets.size(); n++) {
      Net& N = db_.nets[n];
      if (!N.dead && N.pins.empty() && !isPG(N.use)) db_.deleteNet((int)n);
    }
    if (!missing_.empty()) {
      std::string s;
      int k = 0;
      for (auto& c : missing_) { if (k++ < 8) s += " " + c.first + strf("(x%d)", c.second); }
      fail("VLG", 12, "%d cell types have no LEF macro and no module:%s", (int)missing_.size(), s.c_str());
    }
    db_.linked = true;
  }

 private:
  Db& db_;
  std::vector<int> uf_;
  std::vector<char> isPort_;
  std::map<std::string, int> missing_;
  int zero_ = -1, one_ = -1;

  int newNet(const std::string& name) {
    std::string n = name;
    if (db_.netByName.count(n)) n = db_.uniqueNetName(name + "_");
    int id = db_.addNet(n);
    uf_.resize(db_.nets.size());
    uf_[id] = id;
    return id;
  }
  int find(int a) { while (uf_[a] != a) { uf_[a] = uf_[uf_[a]]; a = uf_[a]; } return a; }
  int constNet(bool one) {
    int& r = one ? one_ : zero_;
    if (r < 0) { r = newNet(one ? "const1_net" : "const0_net"); db_.nets[r].use = Use::TIEOFF; }
    return r;
  }
  int netOf(const VModule& m, const std::string& pre, std::vector<int>& map, int b) {
    if (b == kOpen) return -1;
    if (b == kZero) return constNet(false);
    if (b == kOne) return constNet(true);
    if (map[b] == -100) map[b] = newNet(pre + m.bitName[b]);
    return map[b];
  }
  void join(int a, int b) {  // a := b, prefer to keep port nets
    a = find(a); b = find(b);
    if (a == b) return;
    isPort_.resize(db_.nets.size(), 0);
    if (isPort_[a] && !isPort_[b]) std::swap(a, b);
    uf_[a] = b;
  }
  void resolveAliases() {
    for (size_t n = 0; n < db_.nets.size(); n++) {
      int r = find((int)n);
      if (r == (int)n) continue;
      std::vector<int> ps = db_.nets[n].pins;
      for (int p : ps) db_.connect(p, r);
      if (db_.nets[n].use == Use::TIEOFF) db_.nets[r].use = Use::TIEOFF;
      db_.deleteNet((int)n);
    }
  }
  void expand(const VModule& m, const std::string& pre, std::vector<int>& map) {
    for (auto& a : m.aliases) {
      int l = netOf(m, pre, map, a.first), r = netOf(m, pre, map, a.second);
      if (l >= 0 && r >= 0) join(l, r);
    }
    for (int b : m.supply0) join(netOf(m, pre, map, b), constNet(false));
    for (int b : m.supply1) join(netOf(m, pre, map, b), constNet(true));
    for (auto& in : m.insts) {
      int mac = db_.findMacro(in.cell);
      if (mac >= 0) {
        leaf(m, pre, map, in, mac);
        continue;
      }
      auto it = g_mods.find(in.cell);
      if (it == g_mods.end()) { missing_[in.cell]++; continue; }
      const VModule& c = it->second;
      std::vector<int> cm(c.bitName.size(), -100);
      for (size_t k = 0; k < in.conns.size(); k++) {
        const VConn& cn = in.conns[k];
        if (!cn.named && k >= c.portOrder.size()) fail("VLG", 13, "too many connections on %s%s", pre.c_str(), in.name.c_str());
        const std::string& pn = cn.named ? cn.port : c.portOrder[k];
        auto s = c.sigs.find(pn);
        if (s == c.sigs.end()) fail("VLG", 14, "module %s has no port %s", in.cell.c_str(), pn.c_str());
        int w = s->second.width(), nb = (int)cn.bits.size();
        for (int j = 0; j < std::min(w, nb); j++)
          cm[s->second.base + w - 1 - j] = netOf(m, pre, map, cn.bits[nb - 1 - j]);
      }
      expand(c, pre + in.name + "/", cm);
    }
  }
  void leaf(const VModule& m, const std::string& pre, std::vector<int>& map, const VInst& in, int mac) {
    std::string nm = pre + in.name;
    if (db_.instByName.count(nm)) nm = db_.uniqueInstName(nm + "_");
    int id = db_.addInst(nm, mac);
    for (size_t k = 0; k < in.conns.size(); k++) {
      const VConn& cn = in.conns[k];
      const Macro& M = db_.macros[mac];
      if (!cn.named) {
        // Positional: signal terminals in LEF order.
        int idx = -1, c = -1;
        for (size_t t = 0; t < M.terms.size(); t++)
          if (!isPG(M.terms[t].use) && ++c == (int)k) { idx = (int)t; break; }
        if (idx >= 0 && !cn.bits.empty()) db_.connect(db_.insts[id].pins[idx], netOf(m, pre, map, cn.bits.back()));
        continue;
      }
      int nb = (int)cn.bits.size();
      int t = M.findTerm(cn.port);
      if (t >= 0) {
        if (nb > 0) {
          int n = netOf(m, pre, map, cn.bits[nb - 1]);
          if (n >= 0) db_.connect(db_.insts[id].pins[t], n);
        }
        continue;
      }
      // Bus pins of a macro: PORT[i]
      int hit = 0;
      for (int j = 0; j < nb; j++) {
        int u = M.findTerm(cn.port + "[" + std::to_string(j) + "]");
        if (u < 0) continue;
        hit++;
        int n = netOf(m, pre, map, cn.bits[nb - 1 - j]);
        if (n >= 0) db_.connect(db_.insts[id].pins[u], n);
      }
      if (!hit && nb > 0) warn("VLG", 15, "cell %s has no pin %s (instance %s)", in.cell.c_str(), cn.port.c_str(), nm.c_str());
    }
  }
};

std::string vname(const std::string& n) {
  static const std::unordered_set<std::string> kw = {"input", "output", "inout", "wire", "module", "endmodule", "assign", "reg", "begin", "end", "if", "else", "case", "for", "supply0", "supply1", "tri", "always", "initial", "and", "or", "not", "nand", "nor", "xor", "xnor", "buf"};
  bool ok = !n.empty() && (isalpha((unsigned char)n[0]) || n[0] == '_') && !kw.count(n);
  for (char c : n) if (!isalnum((unsigned char)c) && c != '_' && c != '$') ok = false;
  return ok ? n : "\\" + n + " ";
}

}  // namespace

void clearVerilog() { g_mods.clear(); }

void readVerilog(const std::string& file) {
  Timer t;
  VParser p(file);
  int n = p.run();
  info("VLG", 1, "%s: %d module(s), %.2fs", file.substr(file.rfind('/') + 1).c_str(), n, t.sec());
}

void linkDesign(Db& db, const std::string& top) {
  std::string t = top;
  if (t.empty()) {
    // The only module that nobody instantiates.
    std::set<std::string> used;
    for (auto& m : g_mods) for (auto& i : m.second.insts) used.insert(i.cell);
    for (auto& m : g_mods) if (!used.count(m.first)) { if (!t.empty()) fail("VLG", 16, "several top candidates; give the top module name"); t = m.first; }
  }
  Linker l(db);
  l.run(t);
  int np = 0;
  for (auto& n : db.nets) if (!n.dead) np += (int)n.pins.size();
  int nn = 0;
  for (auto& n : db.nets) nn += !n.dead;
  info("VLG", 2, "linked %s: %d instances, %d nets, %d ports, %d connected pins", t.c_str(), db.liveInsts(), nn, (int)db.ports.size(), np);
}

void writeVerilog(const Db& db, const std::string& file, bool powerPins, const std::vector<std::string>& dropCells) {
  FILE* f = fopen(file.c_str(), "w");
  if (!f) fail("VLG", 20, "cannot write %s", file.c_str());
  // Collect ports into buses.
  struct Bus { std::string name; PinDir dir; int lo = INT32_MAX, hi = INT32_MIN; bool bus = false; };
  std::vector<Bus> bus;
  std::unordered_map<std::string, int> bidx;
  auto split = [](const std::string& n, std::string& b, int& i) {
    size_t l = n.rfind('[');
    if (l == std::string::npos || n.back() != ']' || l == 0) return false;
    for (size_t k = l + 1; k + 1 < n.size(); k++) if (!isdigit((unsigned char)n[k])) return false;
    b = n.substr(0, l);
    i = atoi(n.c_str() + l + 1);
    return true;
  };
  std::unordered_set<std::string> portBits;
  for (auto& p : db.ports) {
    if (p.dead || (isPG(p.use) && !powerPins)) continue;
    std::string b;
    int i = 0;
    bool isBus = split(p.name, b, i);
    if (!isBus) b = p.name;
    auto it = bidx.find(b);
    if (it == bidx.end()) { bidx[b] = (int)bus.size(); Bus x; x.name = b; x.dir = p.dir; x.bus = isBus; bus.push_back(x); it = bidx.find(b); }
    if (isBus) { Bus& x = bus[it->second]; x.lo = std::min(x.lo, i); x.hi = std::max(x.hi, i); }
    portBits.insert(p.name);
  }
  auto ref = [&](const std::string& n) {
    if (portBits.count(n)) {
      std::string b; int i;
      if (split(n, b, i)) return vname(b) + "[" + std::to_string(i) + "]";
    }
    return vname(n);
  };
  fprintf(f, "// Written by HuePnR\nmodule %s (", vname(db.design).c_str());
  for (size_t k = 0; k < bus.size(); k++) fprintf(f, "%s\n    %s", k ? "," : "", vname(bus[k].name).c_str());
  fprintf(f, ");\n");
  for (auto& b : bus) {
    const char* d = b.dir == PinDir::INPUT ? "input" : b.dir == PinDir::OUTPUT ? "output" : "inout";
    if (b.bus) fprintf(f, "  %s [%d:%d] %s;\n", d, b.hi, b.lo, vname(b.name).c_str());
    else fprintf(f, "  %s %s;\n", d, vname(b.name).c_str());
  }
  std::vector<std::string> wires;
  for (auto& n : db.nets) {
    if (n.dead || portBits.count(n.name)) continue;
    if (isPG(n.use) && !powerPins) continue;
    if (n.pins.empty() && !isPG(n.use)) continue;
    wires.push_back(vname(n.name));
  }
  std::sort(wires.begin(), wires.end());  // the same text for the same netlist
  for (auto& w : wires) fprintf(f, "  wire %s;\n", w.c_str());
  // Ports whose net has another name.
  for (auto& p : db.ports) {
    if (p.dead || (isPG(p.use) && !powerPins)) continue;
    int n = db.pins[p.pin].net;
    if (n < 0 || db.nets[n].name == p.name) continue;
    if (p.dir == PinDir::INPUT) fprintf(f, "  assign %s = %s;\n", ref(db.nets[n].name).c_str(), ref(p.name).c_str());
    else fprintf(f, "  assign %s = %s;\n", ref(p.name).c_str(), ref(db.nets[n].name).c_str());
  }
  std::unordered_set<int> drop;
  for (size_t m = 0; m < db.macros.size(); m++)
    for (auto& pat : dropCells) if (globMatch(pat, db.macros[m].name)) drop.insert((int)m);
  for (auto& i : db.insts) {
    if (i.dead || drop.count(i.macro)) continue;
    const Macro& m = db.mac(i);
    fprintf(f, "  %s %s (", m.name.c_str(), vname(i.name).c_str());
    bool first = true;
    // Macro buses must be written as a concatenation.
    std::vector<char> done(m.terms.size(), 0);
    for (size_t t = 0; t < m.terms.size(); t++) {
      if (done[t]) continue;
      if (isPG(m.terms[t].use) && !powerPins) continue;
      std::string b; int ix;
      if (split(m.terms[t].name, b, ix)) {
        std::map<int, int, std::greater<int>> bits;
        for (size_t u = t; u < m.terms.size(); u++) {
          std::string b2; int i2;
          if (split(m.terms[u].name, b2, i2) && b2 == b) { bits[i2] = (int)u; done[u] = 1; }
        }
        bool any = false;
        for (auto& q : bits) any |= db.pins[i.pins[q.second]].net >= 0;
        if (!any) continue;
        fprintf(f, "%s\n    .%s({", first ? "" : ",", vname(b).c_str());
        bool f2 = true;
        for (auto& q : bits) {
          int n = db.pins[i.pins[q.second]].net;
          fprintf(f, "%s%s", f2 ? "" : ", ", n >= 0 ? ref(db.nets[n].name).c_str() : "1'bz");
          f2 = false;
        }
        fprintf(f, "})");
        first = false;
        continue;
      }
      int n = db.pins[i.pins[t]].net;
      if (n < 0) continue;
      std::string nn = db.nets[n].use == Use::TIEOFF && db.netDriver(n) < 0
                           ? (db.nets[n].name.rfind("const1", 0) == 0 ? "1'b1" : "1'b0") : ref(db.nets[n].name);
      fprintf(f, "%s\n    .%s(%s)", first ? "" : ",", vname(m.terms[t].name).c_str(), nn.c_str());
      first = false;
    }
    fprintf(f, ");\n");
  }
  fprintf(f, "endmodule\n");
  fclose(f);
  info("VLG", 3, "wrote %s", file.c_str());
}

}  // namespace hue

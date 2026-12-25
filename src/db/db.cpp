#include "db/db.h"

#include <climits>

#include "util/log.h"

namespace hue {

const char* useName(Use u) {
  static const char* n[] = {"SIGNAL", "CLOCK", "POWER", "GROUND", "ANALOG", "RESET", "SCAN", "TIEOFF"};
  return n[(int)u];
}
Use parseUse(const std::string& s) {
  for (int i = 0; i < 8; i++)
    if (s == useName((Use)i)) return (Use)i;
  return Use::SIGNAL;
}

int Layer::spacingFor(int w, int prl) const {
  int s = spacing;
  if (!tblSp.empty()) {
    int r = 0;
    for (size_t i = 0; i < tblWidth.size(); i++)
      if (w > tblWidth[i] || (i == 0)) r = (int)i;
    // LEF: a row applies when the width is greater than its WIDTH value. Tables are normally
    // written with the threshold itself still in the lower class.
    int c = 0;
    for (size_t i = 0; i < tblPrl.size(); i++)
      if (prl > tblPrl[i] || i == 0) c = (int)i;
    s = std::max(s, tblSp[r][std::min(c, (int)tblSp[r].size() - 1)]);
  }
  for (auto& g : ranges)
    if (w >= g.lo && w <= g.hi) s = std::max(s, g.spacing);
  return s;
}
int Layer::maxSpacing() const {
  int s = spacing;
  for (auto& r : tblSp)
    for (int v : r) s = std::max(s, v);
  for (auto& g : ranges) s = std::max(s, g.spacing);
  return s;
}

void ViaDef::finish() {
  auto box = [](const std::vector<Rect>& v) {
    Rect b = Rect::empty();
    for (auto& r : v) b.merge(r);
    if (v.empty()) b = Rect();
    return b;
  };
  botBox = box(botR);
  cutBox = box(cutR);
  topBox = box(topR);
}

int Db::addMacro(Macro m) {
  auto it = macroByName.find(m.name);
  if (it != macroByName.end()) {
    // A liberty-only placeholder is replaced by the physical view.
    int id = it->second;
    if (macros[id].fromLiberty) { macros[id] = std::move(m); return id; }
    return id;
  }
  int id = (int)macros.size();
  macroByName[m.name] = id;
  macros.push_back(std::move(m));
  return id;
}
int Db::findMacro(const std::string& n) const {
  auto it = macroByName.find(n);
  return it == macroByName.end() ? -1 : it->second;
}

void Db::clearDesign() {
  design.clear();
  linked = false;
  die = core = Rect();
  insts.clear(); nets.clear(); pins.clear(); ports.clear();
  rows.clear(); tracks.clear(); pblocks.clear(); rblocks.clear();
  instByName.clear(); netByName.clear(); portByName.clear();
  uniq_.clear();
  netlistRev++; placeRev++; routeRev++;
}

int Db::addInst(const std::string& name, int macro) {
  int id = (int)insts.size();
  insts.emplace_back();
  Inst& i = insts.back();
  i.name = name;
  i.macro = macro;
  const Macro& m = macros[macro];
  i.pins.resize(m.terms.size());
  for (size_t t = 0; t < m.terms.size(); t++) {
    i.pins[t] = (int)pins.size();
    Pin p;
    p.inst = id;
    p.term = (int)t;
    pins.push_back(p);
  }
  instByName[name] = id;
  netlistRev++;
  return id;
}

int Db::addNet(const std::string& name, Use use) {
  int id = (int)nets.size();
  nets.emplace_back();
  nets.back().name = name;
  nets.back().use = use;
  nets.back().special = isPG(use);
  netByName[name] = id;
  netlistRev++;
  return id;
}

int Db::addPort(const std::string& name, PinDir dir) {
  int id = (int)ports.size();
  ports.emplace_back();
  Port& p = ports.back();
  p.name = name;
  p.dir = dir;
  p.pin = (int)pins.size();
  Pin q;
  q.inst = -1;
  q.term = id;
  pins.push_back(q);
  portByName[name] = id;
  netlistRev++;
  return id;
}

void Db::connect(int pin, int net) {
  if (pins[pin].net == net) return;
  disconnect(pin);
  if (net < 0) return;
  pins[pin].net = net;
  nets[net].pins.push_back(pin);
  netlistRev++;
}
void Db::disconnect(int pin) {
  int n = pins[pin].net;
  if (n < 0) return;
  auto& v = nets[n].pins;
  for (size_t i = 0; i < v.size(); i++)
    if (v[i] == pin) { v.erase(v.begin() + i); break; }
  pins[pin].net = -1;
  netlistRev++;
}
void Db::deleteInst(int id) {
  Inst& i = insts[id];
  if (i.dead) return;
  for (int p : i.pins) disconnect(p);
  auto it = instByName.find(i.name);
  if (it != instByName.end() && it->second == id) instByName.erase(it);
  i.dead = true;
  i.stat = PStat::NONE;
  netlistRev++;
}
void Db::deleteNet(int id) {
  Net& n = nets[id];
  if (n.dead) return;
  while (!n.pins.empty()) disconnect(n.pins.back());
  auto it = netByName.find(n.name);
  if (it != netByName.end() && it->second == id) netByName.erase(it);
  n.dead = true;
  n.wires.clear(); n.vias.clear(); n.guides.clear(); n.patches.clear();
  netlistRev++;
}

bool Db::swapMacro(int inst, int macro) {
  Inst& i = insts[inst];
  if (i.macro == macro) return true;
  const Macro& a = macros[i.macro];
  const Macro& b = macros[macro];
  std::vector<int> np(b.terms.size(), -1);
  for (size_t t = 0; t < a.terms.size(); t++) {
    int u = b.findTerm(a.terms[t].name);
    if (u < 0) {
      if (pins[i.pins[t]].net >= 0) return false;
      continue;
    }
    np[u] = i.pins[t];
  }
  for (size_t u = 0; u < np.size(); u++) {
    if (np[u] < 0) {
      np[u] = (int)pins.size();
      Pin p;
      p.inst = inst;
      pins.push_back(p);
    }
    pins[np[u]].term = (int)u;
  }
  insts[inst].pins = np;
  insts[inst].macro = macro;
  netlistRev++;
  return true;
}

std::string Db::uniqueInstName(const std::string& prefix) {
  int& k = uniq_["i:" + prefix];
  for (;;) {
    std::string n = prefix + std::to_string(++k);
    if (!instByName.count(n)) return n;
  }
}
void Db::swapNetNames(int a, int b) {
  std::swap(nets[a].name, nets[b].name);
  netByName[nets[a].name] = a;
  netByName[nets[b].name] = b;
}

std::string Db::uniqueNetName(const std::string& prefix) {
  int& k = uniq_["n:" + prefix];
  for (;;) {
    std::string n = prefix + std::to_string(++k);
    if (!netByName.count(n)) return n;
  }
}
int Db::findInst(const std::string& n) const {
  auto it = instByName.find(n);
  return it == instByName.end() ? -1 : it->second;
}
int Db::findNet(const std::string& n) const {
  auto it = netByName.find(n);
  return it == netByName.end() ? -1 : it->second;
}
int Db::findPort(const std::string& n) const {
  auto it = portByName.find(n);
  return it == portByName.end() ? -1 : it->second;
}
int Db::findPin(const std::string& n) const {
  int p = findPort(n);
  if (p >= 0) return ports[p].pin;
  size_t s = n.rfind('/');
  if (s == std::string::npos) return -1;
  int i = findInst(n.substr(0, s));
  if (i < 0) return -1;
  int t = macros[insts[i].macro].findTerm(n.substr(s + 1));
  return t < 0 ? -1 : insts[i].pins[t];
}

Rect Db::instBox(int inst) const {
  const Inst& i = insts[inst];
  return Rect(i.x, i.y, i.x + instW(i), i.y + instH(i));
}
Rect Db::termRect(const Inst& i, const Rect& r) const {
  const Macro& m = mac(i);
  return orientRect(r, i.o, m.w, m.h).shift(i.x, i.y);
}
Point Db::pinLoc(int pin) const {
  const Pin& p = pins[pin];
  if (p.inst < 0) return ports[p.term].loc();
  const Inst& i = insts[p.inst];
  const MTerm& t = mac(i).terms[p.term];
  if (t.shapes.empty()) return instBox(p.inst).center();
  // Use the largest shape on the topmost layer.
  const LShape* best = &t.shapes[0];
  for (auto& s : t.shapes)
    if (s.layer > best->layer || (s.layer == best->layer && s.r.area() > best->r.area())) best = &s;
  return termRect(i, best->r).center();
}
void Db::pinShapes(int pin, std::vector<LShape>& out) const {
  out.clear();
  const Pin& p = pins[pin];
  if (p.inst < 0) {
    const Port& q = ports[p.term];
    if (q.placed) out.push_back({q.layer, q.box});
    for (auto& s : q.extra) out.push_back(s);
    return;
  }
  const Inst& i = insts[p.inst];
  for (auto& s : mac(i).terms[p.term].shapes) out.push_back({s.layer, termRect(i, s.r)});
}
bool Db::pinPlaced(int pin) const {
  const Pin& p = pins[pin];
  if (p.inst < 0) return ports[p.term].placed;
  return insts[p.inst].stat != PStat::NONE;
}

std::string Db::pinName(int pin) const {
  const Pin& p = pins[pin];
  if (p.inst < 0) return ports[p.term].name;
  return insts[p.inst].name + "/" + macOf(p.inst).terms[p.term].name;
}
PinDir Db::pinDir(int pin) const {
  const Pin& p = pins[pin];
  if (p.inst < 0) {
    PinDir d = ports[p.term].dir;
    if (d == PinDir::INPUT) return PinDir::OUTPUT;
    if (d == PinDir::OUTPUT) return PinDir::INPUT;
    return d;
  }
  return macOf(p.inst).terms[p.term].dir;
}
bool Db::isDriver(int pin) const {
  PinDir d = pinDir(pin);
  return d == PinDir::OUTPUT;
}
Use Db::pinUse(int pin) const {
  const Pin& p = pins[pin];
  if (p.inst < 0) return ports[p.term].use;
  return macOf(p.inst).terms[p.term].use;
}
static uint64_t mix(uint64_t h, uint64_t x) {
  h = (h ^ x) * 0x9e3779b97f4a7c15ull;
  return h ^ (h >> 29);
}
uint64_t Db::pinKey(int net) const {
  uint64_t h = 1;  // the order of the pins does not matter
  for (int p : nets[net].pins) h += mix(0x51ull, (uint64_t)p + 1);
  return h;
}
uint64_t Db::placeKey(int net) const {
  uint64_t h = 1;
  for (int p : nets[net].pins) {
    const Pin& P = pins[p];
    uint64_t k = mix(0x51ull, (uint64_t)p + 1);
    if (P.inst >= 0) {
      const Inst& I = insts[P.inst];
      k = mix(mix(mix(k, (uint64_t)I.macro + 1), ((uint64_t)(uint32_t)I.x << 32) | (uint32_t)I.y), (uint64_t)I.o + 1);
    } else if (pinPlaced(p)) {
      Point q = pinLoc(p);
      k = mix(k, ((uint64_t)(uint32_t)q.x << 32) | (uint32_t)q.y);
    }
    h += k;
  }
  return h;
}
int Db::netDriver(int net) const {
  int io = -1;
  for (int p : nets[net].pins) {
    PinDir d = pinDir(p);
    if (d == PinDir::OUTPUT) return p;
    if (d == PinDir::INOUT && io < 0) io = p;
  }
  return io;
}
int64_t Db::hpwl(int net) const {
  const Net& n = nets[net];
  if (n.pins.size() < 2) return 0;
  Rect b = Rect::empty();
  int k = 0;
  for (int p : n.pins)
    if (pinPlaced(p)) { b.merge(pinLoc(p)); k++; }
  return k < 2 ? 0 : (int64_t)b.w() + b.h();
}
int64_t Db::totalHpwl() const {
  int64_t s = 0;
  for (size_t i = 0; i < nets.size(); i++)
    if (!nets[i].dead && !isPG(nets[i].use)) s += hpwl((int)i);
  return s;
}
int Db::liveInsts() const {
  int k = 0;
  for (auto& i : insts) k += !i.dead;
  return k;
}
int Db::rowHeight() const {
  if (!rows.empty()) return tech.sites[rows[0].site].h;
  return tech.sites.empty() ? 0 : tech.sites[0].h;
}
int Db::siteWidth() const {
  if (!rows.empty()) return rows[0].step;
  return tech.sites.empty() ? 0 : tech.sites[0].w;
}
const TrackGrid* Db::prefTracks(int layer) const {
  bool vert = !tech.layers[layer].horizontal;
  for (auto& t : tracks)
    if (t.layer == layer && t.vertical == vert) return &t;
  return nullptr;
}
double Db::coreArea() const {
  double a = 0;
  for (auto& r : rows) a += (double)r.n * r.step * tech.sites[r.site].h;
  for (size_t k = 0; k < insts.size(); k++) {
    const Inst& i = insts[k];
    if (i.dead || i.stat == PStat::NONE || mac(i).isCore()) continue;
    Rect b = instBox((int)k);
    for (auto& r : rows) {
      Rect q(r.x, r.y, r.x + r.n * r.step, r.y + tech.sites[r.site].h);
      if (q.overlaps(b)) a -= (double)(std::min(q.hx, b.hx) - std::max(q.lx, b.lx)) * (std::min(q.hy, b.hy) - std::max(q.ly, b.ly));
    }
  }
  return a;
}
bool Db::hasPlacement() const {
  for (auto& i : insts)
    if (!i.dead && i.stat == PStat::NONE) return false;
  return !insts.empty();
}
bool Db::hasRoutes() const {
  for (auto& n : nets)
    if (!n.dead && (!n.wires.empty() || !n.vias.empty())) return true;
  return false;
}
void Db::clearRoutes(bool keepGuides) {
  for (auto& n : nets) {
    n.wires.clear(); n.vias.clear(); n.patches.clear();
    n.routed = false;
    if (!keepGuides) n.guides.clear();
  }
  routeRev++;
}

}  // namespace hue

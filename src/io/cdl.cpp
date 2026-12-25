// HuePnR - SPICE (CDL) netlist for LVS.
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "io/io.h"
#include "util/log.h"

namespace hue {

static std::string upper(std::string s) {
  for (char& c : s) c = (char)toupper((unsigned char)c);
  return s;
}

// Pin order of every subcircuit in a CDL file.
static void readSubckts(const std::string& file, std::map<std::string, std::vector<std::string>>& sub) {
  std::ifstream f(file);
  if (!f) fail("CDL", 1, "cannot read %s", file.c_str());
  std::string line, next;
  auto finish = [&](const std::string& s) {
    std::istringstream is(s);
    std::string w, name;
    is >> w;
    if (upper(w) != ".SUBCKT" || !(is >> name)) return;
    auto& v = sub[name];
    v.clear();
    while (is >> w) if (w.find('=') == std::string::npos) v.push_back(w);
  };
  while (std::getline(f, next)) {
    if (!next.empty() && next[0] == '+') { line += " " + next.substr(1); continue; }
    if (!line.empty() && line[0] == '.') finish(line);
    line = next;
  }
  if (!line.empty()) finish(line);
}

void writeCdl(const Db& db, const std::string& file, const std::vector<std::string>& masters, bool fillers) {
  std::map<std::string, std::vector<std::string>> sub;
  for (auto& m : masters) readSubckts(m, sub);
  FILE* f = fopen(file.c_str(), "w");
  if (!f) fail("CDL", 2, "cannot write %s", file.c_str());
  // SPICE netlists are folded at 80 columns.
  int col = 0;
  auto word = [&](const std::string& w) {
    if (col + (int)w.size() + 1 > 78) { fprintf(f, "\n+"); col = 1; }
    fprintf(f, "%s%s", col ? " " : "", w.c_str());
    col += (int)w.size() + 1;
  };
  auto end = [&] { fprintf(f, "\n"); col = 0; };
  fprintf(f, "* Written by HuePnR\n");
  for (auto& m : masters) fprintf(f, "* cells from %s\n", m.c_str());
  word(".SUBCKT");
  word(db.design);
  std::set<int> seen;
  for (auto& p : db.ports) {
    if (p.dead) continue;
    int n = db.pins[p.pin].net;
    if (n < 0) continue;
    if (seen.insert(n).second) word(db.nets[n].name);
    else warn("CDL", 5, "port %s shares its net with another port, it is left out", p.name.c_str());
  }
  for (size_t n = 0; n < db.nets.size(); n++)
    if (!db.nets[n].dead && isPG(db.nets[n].use) && seen.insert((int)n).second) word(db.nets[n].name);
  end();
  int open = 0, count = 0;
  std::set<std::string> missing;
  for (auto& i : db.insts) {
    if (i.dead) continue;
    const Macro& m = db.mac(i);
    if (!fillers && m.isFiller()) continue;
    auto it = sub.find(m.name);
    if (it == sub.end()) { missing.insert(m.name); continue; }
    word("X" + i.name);
    for (auto& pin : it->second) {
      int n = -1;
      for (size_t t = 0; t < m.terms.size() && n < 0; t++) if (m.terms[t].name == pin) n = db.pins[i.pins[t]].net;
      if (n >= 0) word(db.nets[n].name);
      else word("nc_" + std::to_string(open++));
    }
    word(m.name);
    end();
    count++;
  }
  fprintf(f, ".ENDS\n");
  fclose(f);
  for (auto& m : missing) warn("CDL", 3, "no subcircuit for %s, its instances are left out", m.c_str());
  info("CDL", 4, "wrote %d instances to %s, %d unconnected pins", count, file.c_str(), open);
}

}  // namespace hue

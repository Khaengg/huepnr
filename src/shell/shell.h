// HuePnR - Tcl shell: command registration, argument parsing and object lookup.
#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "db/db.h"
#include "grt/grt.h"
#include "cts/cts.h"
#include "rcx/rcx.h"
#include "rsz/rsz.h"
#include "sta/sta.h"

struct Tcl_Interp;

namespace hue {

// Everything a session owns.
struct App {
  Db db;
  Sta sta;
  GlobalRouter grt;
  Resizer rsz;
  ClockTree cts;
  Extractor rcx;
  Tcl_Interp* tcl = nullptr;
  std::string scriptDir;
  App() : sta(db), grt(db), rsz(db, sta), cts(db, sta), rcx(db) {}
};
App& app();

class Args {
 public:
  std::string cmd;
  std::vector<std::string> pos;   // positional arguments
  std::vector<std::string> raw;   // all arguments as entered

  bool flag(const char* f) const;
  bool has(const char* k) const;
  std::string str(const char* k, const std::string& def = "") const;
  double num(const char* k, double def) const;
  int integer(const char* k, int def) const;
  std::vector<std::string> all(const char* k) const;  // every occurrence of a repeated key
  std::vector<std::string> list(const char* k) const;  // value split as a Tcl list
  std::vector<double> nums(const char* k) const;

  // Result of the command.
  void ret(const std::string& s) { result = s; isList = false; }
  void ret(double v);
  void retList(std::vector<std::string> v) { items = std::move(v); isList = true; }

  std::string result;
  std::vector<std::string> items;
  bool isList = false;
  std::vector<std::pair<std::string, std::string>> kv;
};

using CmdFn = std::function<void(Args&)>;
// keys take a value, flags do not. maxPos < 0 means any number of positional arguments. An option
// that ends in ~ is accepted without effect; the shell says so when a script uses it.
void addCmd(const char* name, const char* group, const char* help, std::vector<const char*> keys, std::vector<const char*> flags, int minPos, int maxPos, CmdFn fn);

std::vector<std::string> tclList(const std::string& s);
std::string tclMerge(const std::vector<std::string>& v);
double toNum(const std::string& s, const std::string& what);
bool evalScript(const std::string& script, std::string& result);  // false on error

// --- design objects as Tcl values: "port:clk", "pin:u1/A", "cell:u1", "net:n1", "clock:clk"
struct Obj {
  enum Kind { NONE, PORT, PIN, CELL, NET, CLOCK, LIBCELL, LIBPIN, MACRO } kind = NONE;
  int id = -1;
  std::string name;  // for library objects
};
std::string objToken(const Obj& o);
std::string objName(const Obj& o);
// kinds: letters tried in order for untyped names: p=port i=pin c=cell n=net k=clock l=lib cell
std::vector<Obj> resolve(const std::string& arg, const std::string& kinds, bool quiet = false);
// Pins behind ports, pins (and cells when cellPins is set).
std::vector<int> resolvePins(const std::string& arg, const std::string& kinds = "pi");
std::vector<int> resolveClocks(const std::string& arg);
std::vector<int> resolveNets(const std::string& arg);
std::vector<int> resolveInsts(const std::string& arg);

int needLayer(const std::string& name);  // routing layer by name

void registerAll();
void registerIo();
void registerObjects();
void registerSdc();
void registerSta();
void registerPhys();
void registerRoute();
void registerOpt();

// Layers and adjustments set by the user for global routing.
GrtOptions& grtOptions();
// IR drop per instance of the last analyze_power_grid runs, by net name.
std::map<std::string, std::vector<float>>& irMaps();
// Used by placement: global route of the current locations as a congestion estimate.
bool congestionEstimate(int& nx, int& ny, std::vector<float>& ratio);

}  // namespace hue

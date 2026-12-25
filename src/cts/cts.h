// HuePnR - clock tree synthesis.
//
// Every clock net gets a balanced buffer tree that is built from the registers upwards: sinks are
// grouped into compact clusters, each cluster gets a buffer, and the buffers are the sinks of the
// next level. All registers therefore see the same number of buffers. Gated branches are built
// first and join their parent at the level where the latencies match.
#pragma once
#include <array>
#include <string>
#include <vector>

#include "db/db.h"
#include "sta/sta.h"

namespace hue {

struct CtsOptions {
  std::vector<int> buffers;   // masters to use, empty = chosen from the library
  int rootBuffer = -1;        // master for the first buffer, -1 = automatic
  std::vector<int> nets;      // clock nets, empty = all clocks
  int clusterSize = 0;        // sinks per leaf buffer, 0 = automatic
  double clusterDiameter = 0; // um, 0 = automatic
  double maxSlew = 0;         // ns, 0 = automatic
  bool tune = true;           // resize buffers afterwards to reduce skew
  bool verbose = true;
};

class ClockTree {
 public:
  ClockTree(Db& db, Sta& sta) : db_(db), sta_(sta) {}
  int run(const CtsOptions& o);           // returns the number of buffers inserted
  // Resizes the clock buffers that are already in the design; returns the skew in ns.
  double tune(const CtsOptions& o);

 private:
  struct Buf {
    int macro = -1;
    const LibCell* lc = nullptr;
    double cin = 0, area = 0, maxLoad = 0;  // maxLoad keeps the slew target
    // Rising edge delay; the slew is the slower one of both edges.
    double delay(const Sta& s, double load, double slewIn, double* slewOut = nullptr) const;
  };
  struct Node {
    int pin = -1;               // a sink pin, or
    int buf = -1;               // index into bufs_ for a new buffer
    Point at;
    double cap = 0;
    double lat = 0, latMin = 0;  // to the slowest and fastest register below
    int level = 0;
    std::vector<int> kids;
  };
  struct Load { double cap = 0, elmore = 0, lat = 0, latMin = 0, slew = 0; };  // of a set of nodes seen from a point

  void prepare(const CtsOptions& o);
  void setSlew(double s);
  void collect(int net, std::vector<int>& order, std::vector<char>& seen);
  void buildNet(int net, const CtsOptions& o);
  std::vector<std::vector<int>> cluster(const std::vector<int>& items, int maxN, double maxCap, double maxDiam);
  Load loadOf(const std::vector<int>& items, Point from, std::vector<double>* elmore = nullptr) const;
  std::vector<int> grow(int net, std::vector<int> cur, std::vector<int> wait, const CtsOptions& o, int& levels);
  // Timing of the tree in nodes_, see balance.cpp.
  struct Wire { PiLoad pi; std::vector<double> elmore; };  // behind one driver, elmore per kid
  Wire wireOf(const std::vector<int>& kids, Point from) const;
  double drive(const LibCell& lc, int port, const PiLoad& w, const double in[2], double out[2]) const;
  double sourceDelay(int net, const PiLoad& w, double out[2]) const;
  void open(int net, const std::vector<int>& top);
  std::vector<int> close();
  bool timeTree(double& lo, double& hi);
  bool sourceBuffer(int net, std::vector<int>& top);
  void balance(int net, std::vector<int>& top);
  Point centre(const std::vector<int>& items) const;
  void insert(int net, const std::vector<int>& top);

  Db& db_;
  Sta& sta_;
  std::vector<Buf> bufs_;
  std::vector<Node> nodes_;
  std::vector<Wire> wire_;                    // per node, while a tree is timed
  std::vector<std::array<double, 2>> seen_;   // first and last register behind a node
  int net_ = -1, src_ = -1;                   // the net and the node of its source
  double span_ = 1;
  double slew_ = 0;       // slew target
  double base_ = 0;       // slew of the stage with the least delay per effort
  double stage_ = 0;      // typical delay of one buffer stage
  double stageRef_ = 0;   // the same at the reference slew
  std::vector<double> netLat_, netLatMin_;  // latency below a net that is already built
  int made_ = 0, sinks_ = 0, levels_ = 0, treeNets_ = 0;
};

}  // namespace hue

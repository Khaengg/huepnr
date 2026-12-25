// Timing reports.
#include <algorithm>
#include <cmath>
#include <map>

#include "sta/sta.h"
#include "util/log.h"

namespace hue {

static const char* rfMark(int rf) { return rf == RISE ? "^" : "v"; }

void reportPath(Sta& sta, const TimingPath& p, const std::string& format, const std::set<std::string>& fields, int dg) {
  Db& db = sta.db;
  double tu = sta.timeUnit, cu = sta.capUnit;
  auto num = [&](double v) { return strf("%.*f", dg, v / tu == 0 ? 0.0 : v / tu); };
  if (format == "end" || format == "summary") {
    out("%-50s %-50s %10s", db.pinName(p.startPin).c_str(), db.pinName(p.endPin).c_str(), num(p.slack).c_str());
    return;
  }
  auto clkName = [&](int e) { return e < 0 ? std::string("(none)") : sta.sdc.clocks[e / 2].name; };
  auto edgeTxt = [&](int e) { return e % 2 ? "fall" : "rise"; };
  auto kindOf = [&](int pin, bool start) -> std::string {
    const Pin& P = db.pins[pin];
    int e = start ? p.launchEdge : p.captureEdge;
    if (P.inst < 0) {
      std::string s = start ? "input port" : "output port";
      if (e >= 0) s += " clocked by " + clkName(e);
      return s;
    }
    const LibCell* lc = sta.cell(P.inst);
    std::string s = lc && lc->isICG ? "clock gate" : lc && lc->isLatch ? "latch" : lc && lc->isFF ? "flip-flop" : "cell";
    if (e >= 0) s = std::string(e % 2 ? "falling" : "rising") + " edge-triggered " + s + " clocked by " + clkName(e);
    return s;
  };
  auto shortName = [&](int pin) { const Pin& P = db.pins[pin]; return P.inst < 0 ? db.ports[P.term].name : db.insts[P.inst].name; };
  out("Startpoint: %s (%s)", shortName(p.startPin).c_str(), kindOf(p.startPin, true).c_str());
  out("Endpoint: %s (%s)", shortName(p.endPin).c_str(), kindOf(p.endPin, false).c_str());
  out("Path Group: %s", p.group.c_str());
  out("Path Type: %s", p.mm == MAX ? "max" : "min");
  if (sta.corners.size() > 1) out("Corner: %s", sta.corners[p.corner].name.c_str());
  out(" ");
  bool fs = fields.count("slew") || fields.count("transition"), fc = fields.count("cap") || fields.count("capacitance"), ff = fields.count("fanout"), fn = fields.count("net") || fields.count("nets"),
       fi = fields.count("input_pin") || fields.count("input_pins") || fields.count("input");
  std::string head;
  int w = std::max(8, dg + 5);
  if (ff) head += strf("%7s", "Fanout");
  if (fc) head += strf("%*s", w, "Cap");
  if (fs) head += strf("%*s", w, "Slew");
  head += strf("%*s%*s   %s", w, "Delay", w, "Time", "Description");
  out("%s", head.c_str());
  std::string dash(std::max<size_t>(head.size() + 34, 70), '-');
  out("%s", dash.c_str());
  std::string pad;
  if (ff) pad += std::string(7, ' ');
  if (fc) pad += std::string(w, ' ');
  if (fs) pad += std::string(w, ' ');
  auto line = [&](double inc, double t, const std::string& d, const std::string& lead) { out("%s%*s%*s   %s", lead.c_str(), w, num(inc).c_str(), w, num(t).c_str(), d.c_str()); };
  auto tot = [&](double t, const std::string& d) { out("%s%*s%*s   %s", pad.c_str(), w, "", w, num(t).c_str(), d.c_str()); };
  // Points from .. to-1; input pins of cells only at the end or on request.
  auto points = [&](const std::vector<PathPoint>& v, size_t from, size_t to, double off, double& prev) {
    for (size_t i = from; i < to; i++) {
      const PathPoint& q = v[i];
      const Pin& P = db.pins[q.pin];
      double t = q.arrival + off;
      bool drv = db.isDriver(q.pin);
      if (!drv && !fi && i + 1 < to && P.inst >= 0) continue;
      std::string lead;
      if (ff) lead += drv ? strf("%7d", q.fanout) : std::string(7, ' ');
      if (fc) lead += drv ? strf("%*s", w, strf("%.*f", dg, q.cap / cu).c_str()) : std::string(w, ' ');
      if (fs) lead += strf("%*s", w, num(q.slew).c_str());
      std::string d = std::string(rfMark(q.rf)) + " " + db.pinName(q.pin) + " (" + (P.inst < 0 ? (db.ports[P.term].dir == PinDir::INPUT ? "in" : "out") : db.macOf(P.inst).name) + ")";
      line(t - prev, t, d, lead);
      if (fn && drv && P.net >= 0) out("%s%*s%*s     %s (net)", pad.c_str(), w, "", w, "", db.nets[P.net].name.c_str());
      prev = t;
    }
  };
  bool full = format.find("full_clock") != std::string::npos;
  double prev = 0, tol = 5e-7;
  size_t firstData = 0;
  for (size_t i = 0; i < p.points.size(); i++) if (p.points[i].isClk) firstData = i;  // last clock point: the register clock pin
  bool launchClk = !p.points.empty() && p.points[0].isClk;
  if (p.launchEdge >= 0) {
    line(p.launchTime, p.launchTime, "clock " + clkName(p.launchEdge) + " (" + edgeTxt(p.launchEdge) + " edge)", pad);
    prev = p.launchTime;
    const Clock& k = sta.sdc.clocks[p.launchEdge / 2];
    if (launchClk) {
      if (full && k.propagated) {
        double src = p.points[0].arrival;
        line(src - prev, src, "clock source latency", pad);
        prev = src;
        points(p.points, 0, firstData + 1, 0, prev);
      } else {
        double t = p.points[firstData].arrival;
        line(t - prev, t, std::string("clock network delay (") + (k.propagated ? "propagated)" : "ideal)"), pad);
        prev = t;
        const PathPoint& q = p.points[firstData];
        std::string lead;
        if (ff) lead += std::string(7, ' ');
        if (fc) lead += std::string(w, ' ');
        if (fs) lead += strf("%*s", w, num(q.slew).c_str());
        line(0, t, std::string(rfMark(q.rf)) + " " + db.pinName(q.pin) + " (" + (db.pins[q.pin].inst < 0 ? "in" : db.macOf(db.pins[q.pin].inst).name) + ")", lead);
      }
    } else {
      double lat = p.inputLatency;
      line(lat, p.launchTime + lat, std::string("clock network delay (") + (k.propagated ? "propagated)" : "ideal)"), pad);
      prev = p.launchTime + lat;
    }
  }
  if (!launchClk && !p.points.empty()) {
    if (p.inputDelayClk >= 0 || p.inputDelay != 0) {
      line(p.inputDelay, prev + p.inputDelay, "input external delay", pad);
      prev += p.inputDelay;
    }
    points(p.points, 0, p.points.size(), 0, prev);
  } else points(p.points, firstData + 1, p.points.size(), 0, prev);
  tot(p.arrival, "data arrival time");
  out(" ");
  prev = 0;
  double cur;
  if (p.isMaxDelay) {
    cur = p.captureTime;
    line(cur - p.launchTime, cur, p.mm == MAX ? "max_delay" : "min_delay", pad);
  } else {
    cur = p.captureTime;
    line(cur, cur, "clock " + clkName(p.captureEdge) + " (" + (p.captureEdge >= 0 ? edgeTxt(p.captureEdge) : "") + " edge)", pad);
  }
  prev = cur;
  if (p.captureEdge >= 0) {
    const Clock& k = sta.sdc.clocks[p.captureEdge / 2];
    if (full && k.propagated && !p.clkPoints.empty()) {
      double off = p.captureTime - k.wave[p.captureEdge % 2];
      double src = p.clkPoints[0].arrival + off;
      line(src - prev, src, "clock source latency", pad);
      prev = src;
      points(p.clkPoints, 0, p.clkPoints.size(), off, prev);
      cur = p.captureTime + p.captureLatency;
    } else {
      cur += p.captureLatency;
      line(p.captureLatency, cur, std::string("clock network delay (") + (k.propagated ? "propagated)" : "ideal)"), pad);
    }
    double u = p.mm == MAX ? -p.uncertainty : p.uncertainty;
    if (std::fabs(u) > tol) { cur += u; line(u, cur, "clock uncertainty", pad); }
    if (std::fabs(p.crpr) > tol) { double c = p.mm == MAX ? p.crpr : -p.crpr; cur += c; line(c, cur, "clock reconvergence pessimism", pad); }
    if (p.capturePin >= 0 && !p.isOutputDelay && !(full && k.propagated)) tot(cur, std::string(rfMark(p.captureRf)) + " " + db.pinName(p.capturePin) + " (" + db.macOf(db.pins[p.capturePin].inst).name + ")");
  }
  if (!p.checkName.empty()) {
    double c = p.mm == MAX || p.isOutputDelay ? -p.check : p.check;
    cur += c;
    line(c, cur, p.checkName, pad);
  }
  tot(p.required, "data required time");
  out("%s", dash.c_str());
  tot(p.required, "data required time");
  tot(-p.arrival, "data arrival time");
  out("%s", dash.c_str());
  tot(p.slack, p.slack < 0 ? "slack (VIOLATED)" : "slack (MET)");
  out(" ");
  out(" ");
}

void reportTimingSummary(Sta& sta, int mm) {
  sta.update();
  double tu = sta.timeUnit;
  struct G { double wns = kUnset, tns = 0; int viol = 0, all = 0; };
  std::map<std::string, G> g;
  std::vector<std::string> order = {"reg2reg", "reg2cgate", "in2reg", "in2cgate", "reg2out", "in2out"};
  G tot;
  for (int p : sta.endpoints()) {
    if (sta.endSlack(p, mm) > kUnset / 2) continue;
    TimingPath t;
    if (!sta.worstPathTo(p, mm, t)) continue;
    for (G* x : {&g[sta.pathClass(t)], &tot}) {
      x->wns = std::min(x->wns, t.slack);
      if (t.slack < 0) { x->tns += t.slack; x->viol++; }
      x->all++;
    }
  }
  std::vector<std::string> cols;
  for (auto& o : order) if (g.count(o)) cols.push_back(o);
  std::string sep = "+--------------------+---------+", h = strf("| %-18s |   all   |", mm == MAX ? "Setup mode" : "Hold mode");
  for (auto& c : cols) { sep += "-----------+"; h += strf(" %-9s |", c.c_str()); }
  out("%s", sep.c_str()); out("%s", h.c_str()); out("%s", sep.c_str());
  auto row = [&](const char* n, const std::function<std::string(const G&)>& f) {
    std::string l = strf("| %18s | %7s |", n, f(tot).c_str());
    for (auto& c : cols) l += strf(" %9s |", f(g[c]).c_str());
    out("%s", l.c_str());
  };
  auto sl = [&](double v) { return v > kUnset / 2 ? std::string("N/A") : strf("%.3f", v / tu); };
  row("WNS:", [&](const G& x) { return sl(x.wns); });
  row("TNS:", [&](const G& x) { return strf("%.3f", x.tns / tu); });
  row("Violating Paths:", [&](const G& x) { return strf("%d", x.viol); });
  row("All Paths:", [&](const G& x) { return strf("%d", x.all); });
  out("%s", sep.c_str());
}

void reportCheckTypes(Sta& sta, bool slew, bool cap, bool fanout, int maxLines) {
  std::vector<DrvItem> v;
  sta.drvViolations(v);
  static const char* title[] = {"max slew", "max capacitance", "max fanout"};
  double unit[] = {sta.timeUnit, sta.capUnit, 1};
  bool want[] = {slew, cap, fanout};
  for (int k = 0; k < 3; k++) {
    if (!want[k]) continue;
    int n = 0;
    for (auto& d : v) n += d.kind == k;
    out("%s violations: %d", title[k], n);
    if (!n) continue;
    out("%-50s %10s %10s %10s", "Pin", "Limit", "Actual", "Slack");
    int shown = 0;
    for (auto& d : v) {
      if (d.kind != k || shown++ >= maxLines) continue;
      out("%-50s %10.3f %10.3f %10.3f", sta.db.pinName(d.pin).c_str(), d.limit / unit[k], d.value / unit[k], (d.limit - d.value) / unit[k]);
    }
  }
}

ClockLatency clockLatency(Sta& sta, int clock) {
  sta.update();
  Db& db = sta.db;
  ClockLatency r;
  for (size_t i = 0; i < db.insts.size(); i++) {
    if (db.insts[i].dead) continue;
    const LibCell* lc = sta.cell((int)i);
    if (!lc || lc->isICG || (!lc->isSeq() && !lc->isMacro)) continue;
    for (int p : db.insts[i].pins) {
      if (!sta.isRegClk(p) || sta.clockOfPin(p) != clock) continue;
      double a = sta.clockArrival(p, MAX);
      if (r.sinks == 0 || a < r.min) { r.min = a; r.first = p; }
      if (r.sinks == 0 || a > r.max) { r.max = a; r.last = p; }
      r.avg += a;
      r.sinks++;
    }
  }
  if (r.sinks) r.avg /= r.sinks;
  return r;
}

void reportClockSkew(Sta& sta) {
  double tu = sta.timeUnit;
  for (size_t c = 0; c < sta.sdc.clocks.size(); c++) {
    const Clock& k = sta.sdc.clocks[c];
    if (k.dead || k.pins.empty()) continue;
    ClockLatency r = clockLatency(sta, (int)c);
    if (!r.sinks) continue;
    out("Clock %s: %d sinks", k.name.c_str(), r.sinks);
    out("  latency  min %.4f (%s)", r.min / tu, sta.db.pinName(r.first).c_str());
    out("           max %.4f (%s)", r.max / tu, sta.db.pinName(r.last).c_str());
    out("           avg %.4f", r.avg / tu);
    out("  skew     %.4f", (r.max - r.min) / tu);
  }
}

}  // namespace hue

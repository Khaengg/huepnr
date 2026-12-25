// Delay of a gate that drives a wire with resistance.
//
// The tables know the gate with a plain capacitor. Behind a wire, the resistance hides part of the
// capacitance. After Dartu, Menezes and Pileggi (IEEE TCAD, May 1996) the gate becomes a ramp behind a
// resistor. Both are fitted so that a capacitor Ceff gets the delay and slew of the tables, and Ceff is
// the capacitor that takes as much charge as the wire while the ramp lasts. The waveform that this
// source makes at the wire then gives the delay and the slew.
#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <vector>

#include "sta/sta.h"

namespace hue {
namespace {

// Answer to a ramp from 0 to 1 of duration T, by a network that turns an endless ramp of slope 1
// into t - a + b1 exp(-p1 t) + b2 exp(-p2 t).
struct Response {
  double T, a, b1, p1, b2, p2;

  static Response onePole(double T, double tau) { return {T, tau, tau, 1 / tau, 0, 0}; }

  // The time when the output reaches a level between 0 and 1.
  double cross(double level) const {
    const double goal = level * T, e1 = std::exp(-p1 * T), e2 = std::exp(-p2 * T);
    if (T - a + b1 * e1 + b2 * e2 >= goal) {
      // During the ramp the answer is convex and above t - a, so Newton steps come down to the root.
      double t = std::min(goal + a, T);
      for (int i = 0; i < 30; i++) {
        const double x1 = b1 * std::exp(-p1 * t), x2 = b2 * std::exp(-p2 * t), slope = 1 - p1 * x1 - p2 * x2;
        if (slope <= 1e-9) break;
        const double step = (t - a + x1 + x2 - goal) / slope;
        t -= step;
        if (std::fabs(step) <= 1e-4 * t) break;
      }
      return t;
    }
    // Later the distance to the full level decays.
    const double r1 = b1 * (1 - e1), r2 = b2 * (1 - e2), rest = (1 - level) * T;
    double t = 0;
    for (int i = 0; i < 30; i++) {
      const double x1 = r1 * std::exp(-p1 * t), x2 = r2 * std::exp(-p2 * t), slope = p1 * x1 + p2 * x2;
      if (slope <= 0) break;
      const double step = (x1 + x2 - rest) / slope;
      t += step;
      if (std::fabs(step) <= 1e-4 * (T + t)) break;
    }
    return T + t;
  }
};

// The ramp that has a given slew behind one pole. The pole alone gives a share of that slew. Without
// the ramp the share is 1. Tabulated is the factor to the guess that ramp and pole add up as squares.
class RampTable {
 public:
  explicit RampTable(double span) : span_(span), lo_(0.5 - 0.5 / span), hi_(0.5 + 0.5 / span), pole_(std::log(hi_ / lo_)) {
    factor_.resize(N + 1);
    for (int i = 0; i <= N; i++) {
      const double share = i == 0 ? 1e-4 : i == N ? 0.9995 : (double)i / N, tau = share / pole_, guess = span * std::sqrt(1 - share * share);
      double a = 0, b = 2 * span;
      for (int k = 0; k < 50; k++) {
        const double T = 0.5 * (a + b);
        const Response r = Response::onePole(T, tau);
        (r.cross(hi_) - r.cross(lo_) < 1 ? a : b) = T;
      }
      factor_[i] = 0.5 * (a + b) / guess;
    }
  }
  double lo() const { return lo_; }
  double hi() const { return hi_; }
  double span() const { return span_; }
  double poleSlew() const { return pole_; }  // slew of one pole without a ramp / time constant
  double ramp(double slew, double tau) const {
    const double share = std::min(tau * pole_ / slew, 0.9995), x = share * N;
    const int i = std::min((int)x, N - 1);
    return slew * span_ * std::sqrt(1 - share * share) * (factor_[i] + (factor_[i + 1] - factor_[i]) * (x - i));
  }

 private:
  static constexpr int N = 64;
  double span_, lo_, hi_, pole_;
  std::vector<double> factor_;
};

const RampTable& rampTable(double span) {
  static std::mutex lock;
  static std::map<double, RampTable> all;
  thread_local const RampTable* last = nullptr;
  if (!last || last->span() != span) {
    std::lock_guard<std::mutex> g(lock);
    last = &all.try_emplace(span, span).first->second;
  }
  return *last;
}

}  // namespace

void Sta::gateDelay(const LibCell&, const LibArc& a, int rfOut, double inSlew, double load, double& delay, double& slew) const {
  delay = a.delay[rfOut].eval(inSlew, load);
  slew = a.slew[rfOut].empty() ? 0 : a.slew[rfOut].eval(inSlew, load);
  if (slew < 0) slew = 0;
}

void Sta::gateDelay(const LibCell& lc, const LibArc& a, int rfOut, double inSlew, const PiLoad& w, double span, double& delay, double& slew) const {
  gateDelay(lc, a, rfOut, inSlew, w.c, delay, slew);
  // A wire much faster than the edge hides nothing.
  if (w.r * w.c2 <= 0.002 * slew * span) return;
  double d, s;
  gateDelay(lc, a, rfOut, inSlew, 0.75 * w.c, d, s);
  double rd = (delay - d) / (0.25 * w.c * M_LN2);
  if (rd <= 0) return;
  const RampTable& table = rampTable(span);
  rd = std::min(rd, 0.98 * slew / (table.poleSlew() * w.c));

  // Poles of the resistor with the pi load, and its answer to an endless ramp.
  const double c1 = std::max(w.c1, 1e-3 * w.c), c2 = w.c - c1;
  const double m1 = rd * w.c + w.r * c2, m2 = rd * c1 * w.r * c2, q = 0.5 * (m1 + std::sqrt(m1 * m1 - 4 * m2));
  Response pi;
  pi.a = rd * w.c;
  pi.p1 = q / m2;
  pi.p2 = 1 / q;
  pi.b1 = (1 - pi.p2 * pi.a) / (pi.p1 - pi.p2);
  pi.b2 = pi.a - pi.b1;

  double ceff = w.c, tau = 0;
  for (int it = 0; it < 6; it++) {
    if (it > 0) gateDelay(lc, a, rfOut, inSlew, ceff, delay, slew);
    tau = rd * ceff;
    pi.T = table.ramp(slew, tau);
    // Charge that the pi load and Ceff take during the ramp, both times rd * T.
    const double wire = pi.a * pi.T + pi.b1 * std::expm1(-pi.p1 * pi.T) / pi.p1 + pi.b2 * std::expm1(-pi.p2 * pi.T) / pi.p2;
    const double level = pi.T + tau * std::expm1(-pi.T / tau);
    const double next = std::min(std::max(wire / (rd * level), c1), w.c);
    if (std::fabs(next - ceff) < 1e-3 * w.c) break;
    ceff = next;
  }
  delay += pi.cross(0.5) - Response::onePole(pi.T, tau).cross(0.5);
  slew = pi.cross(table.hi()) - pi.cross(table.lo());
}

}  // namespace hue

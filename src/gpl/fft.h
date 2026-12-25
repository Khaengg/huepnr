// HuePnR - cosine/sine series on a 2D grid, used by the electrostatic density solver.
#pragma once
#include <complex>
#include <vector>

namespace hue {

// Power-of-two complex FFT with precomputed tables.
class Fft {
 public:
  explicit Fft(int n);
  int size() const { return n_; }
  void run(std::complex<float>* a, bool inverse) const;  // no scaling
  // X[k] = sum x[n] cos(pi k (2n+1) / 2N) for two real signals at once (b may be null).
  void dct2(float* a, float* b, std::vector<std::complex<float>>& tmp) const;
  // f[n] = sum c[k] cos(pi k (2n+1) / 2N)
  void cosSeries(float* a, float* b, std::vector<std::complex<float>>& tmp) const;
  // f[n] = sum s[k] sin(pi k (2n+1) / 2N)
  void sinSeries(float* a, float* b, std::vector<std::complex<float>>& tmp) const;

 private:
  int n_, log_;
  std::vector<int> rev_;
  std::vector<std::complex<float>> tw_, half_;  // e^{-2 pi i k/N}, e^{-i pi k/2N}
};

// Solves the Poisson equation for a density map with zero-flux boundaries.
class Poisson {
 public:
  Poisson(int nx, int ny, double binW, double binH);
  // rho is row-major [y * nx + x]; the field points away from dense regions.
  void solve(const std::vector<float>& rho, std::vector<float>& ex, std::vector<float>& ey, std::vector<float>* phi = nullptr);

 private:
  void rows(std::vector<float>& m, int kind);  // transform every row in x: 0 dct2, 1 cos, 2 sin
  void cols(std::vector<float>& m, int kind);
  int nx_, ny_;
  Fft fx_, fy_;
  std::vector<float> wx_, wy_, a_;
};

}  // namespace hue

#include "gpl/fft.h"

#include <cmath>

#include "util/parallel.h"

namespace hue {

using C = std::complex<float>;

Fft::Fft(int n) : n_(n), log_(0) {
  while ((1 << log_) < n) log_++;
  rev_.resize(n);
  for (int i = 0; i < n; i++) {
    int r = 0;
    for (int b = 0; b < log_; b++) if (i >> b & 1) r |= 1 << (log_ - 1 - b);
    rev_[i] = r;
  }
  tw_.resize(n / 2 + 1);
  for (int k = 0; k <= n / 2; k++) tw_[k] = C((float)std::cos(2 * M_PI * k / n), (float)-std::sin(2 * M_PI * k / n));
  half_.resize(n);
  for (int k = 0; k < n; k++) half_[k] = C((float)std::cos(M_PI * k / (2.0 * n)), (float)-std::sin(M_PI * k / (2.0 * n)));
}

void Fft::run(C* a, bool inv) const {
  for (int i = 0; i < n_; i++) if (i < rev_[i]) std::swap(a[i], a[rev_[i]]);
  for (int len = 2; len <= n_; len <<= 1) {
    int h = len / 2, st = n_ / len;
    for (int i = 0; i < n_; i += len)
      for (int k = 0; k < h; k++) {
        C w = tw_[k * st];
        float wr = w.real(), wi = inv ? -w.imag() : w.imag();
        C &u = a[i + k], &v = a[i + k + h];
        float tr = v.real() * wr - v.imag() * wi, ti = v.real() * wi + v.imag() * wr;
        float ur = u.real(), ui = u.imag();
        u = C(ur + tr, ui + ti);
        v = C(ur - tr, ui - ti);
      }
  }
}

void Fft::dct2(float* a, float* b, std::vector<C>& t) const {
  t.resize(n_);
  for (int i = 0; i < n_ / 2; i++) {
    t[i] = C(a[2 * i], b ? b[2 * i] : 0);
    t[n_ - 1 - i] = C(a[2 * i + 1], b ? b[2 * i + 1] : 0);
  }
  run(t.data(), false);
  for (int k = 0; k < n_; k++) {
    C x = t[k], y = std::conj(t[(n_ - k) & (n_ - 1)]);
    C va = 0.5f * (x + y), d = 0.5f * (x - y);
    C vb(d.imag(), -d.real());
    const C& h = half_[k];
    a[k] = va.real() * h.real() - va.imag() * h.imag();
    if (b) b[k] = vb.real() * h.real() - vb.imag() * h.imag();
  }
}

void Fft::cosSeries(float* a, float* b, std::vector<C>& t) const {
  t.resize(n_);
  // V[k] = e^{i pi k / 2N} (X[k] - i X[N-k]) with X[0] = N c0, X[k] = N c[k] / 2; the 1/N of the inverse cancels N.
  for (int k = 0; k < n_; k++) {
    float ak = k ? 0.5f * a[k] : a[0], am = k ? 0.5f * a[n_ - k] : 0;
    C va(ak, -am);
    if (b) {
      float bk = k ? 0.5f * b[k] : b[0], bm = k ? 0.5f * b[n_ - k] : 0;
      va += C(bm, bk);  // i * (bk - i bm)
    }
    C h = std::conj(half_[k]);
    t[k] = C(va.real() * h.real() - va.imag() * h.imag(), va.real() * h.imag() + va.imag() * h.real());
  }
  run(t.data(), true);
  for (int i = 0; i < n_ / 2; i++) {
    a[2 * i] = t[i].real();
    a[2 * i + 1] = t[n_ - 1 - i].real();
    if (b) { b[2 * i] = t[i].imag(); b[2 * i + 1] = t[n_ - 1 - i].imag(); }
  }
}

void Fft::sinSeries(float* a, float* b, std::vector<C>& t) const {
  // sin(pi k (2n+1)/2N) = (-1)^n cos(pi (N-k)(2n+1)/2N)
  auto flip = [&](float* s) {
    if (!s) return;
    s[0] = 0;
    for (int i = 1, j = n_ - 1; i < j; i++, j--) std::swap(s[i], s[j]);
  };
  flip(a);
  flip(b);
  cosSeries(a, b, t);
  for (int i = 1; i < n_; i += 2) { a[i] = -a[i]; if (b) b[i] = -b[i]; }
}

Poisson::Poisson(int nx, int ny, double bw, double bh) : nx_(nx), ny_(ny), fx_(nx), fy_(ny), wx_(nx), wy_(ny) {
  for (int i = 0; i < nx; i++) wx_[i] = (float)(M_PI * i / nx);
  for (int j = 0; j < ny; j++) wy_[j] = (float)(M_PI * j / ny * (bw / bh));
}

void Poisson::rows(std::vector<float>& m, int kind) {
  parallelChunks((ny_ + 1) / 2, [&](int b, int e, int) {
    std::vector<C> t;
    for (int k = b; k < e; k++) {
      float *p = &m[(size_t)2 * k * nx_], *q = 2 * k + 1 < ny_ ? p + nx_ : nullptr;
      if (kind == 0) fx_.dct2(p, q, t); else if (kind == 1) fx_.cosSeries(p, q, t); else fx_.sinSeries(p, q, t);
    }
  }, 16);
}
void Poisson::cols(std::vector<float>& m, int kind) {
  parallelChunks((nx_ + 7) / 8, [&](int b, int e, int) {
    std::vector<C> t;
    std::vector<float> buf((size_t)8 * ny_);
    for (int g = b; g < e; g++) {
      int x0 = g * 8, w = std::min(8, nx_ - x0);
      for (int y = 0; y < ny_; y++) for (int i = 0; i < w; i++) buf[(size_t)i * ny_ + y] = m[(size_t)y * nx_ + x0 + i];
      for (int i = 0; i < w; i += 2) {
        float *p = &buf[(size_t)i * ny_], *q = i + 1 < w ? p + ny_ : nullptr;
        if (kind == 0) fy_.dct2(p, q, t); else if (kind == 1) fy_.cosSeries(p, q, t); else fy_.sinSeries(p, q, t);
      }
      for (int y = 0; y < ny_; y++) for (int i = 0; i < w; i++) m[(size_t)y * nx_ + x0 + i] = buf[(size_t)i * ny_ + y];
    }
  }, 4);
}

void Poisson::solve(const std::vector<float>& rho, std::vector<float>& ex, std::vector<float>& ey, std::vector<float>* phi) {
  a_ = rho;
  rows(a_, 0);
  cols(a_, 0);
  size_t n = (size_t)nx_ * ny_;
  ex.resize(n);
  ey.resize(n);
  if (phi) phi->resize(n);
  float s = 4.0f / (float)n;
  parallelChunks(ny_, [&](int b, int e, int) {
    for (int y = b; y < e; y++)
      for (int x = 0; x < nx_; x++) {
        size_t i = (size_t)y * nx_ + x;
        float w2 = wx_[x] * wx_[x] + wy_[y] * wy_[y];
        float c = a_[i] * s * (x ? 1.f : 0.5f) * (y ? 1.f : 0.5f);
        c = i ? c / w2 : 0;
        ex[i] = c * wx_[x];
        ey[i] = c * wy_[y];
        if (phi) (*phi)[i] = c;
      }
  }, 16);
  rows(ex, 2); cols(ex, 1);
  rows(ey, 1); cols(ey, 2);
  if (phi) { rows(*phi, 1); cols(*phi, 1); }
}

}  // namespace hue

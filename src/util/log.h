// HuePnR - logging, errors, timers and small helpers.
#pragma once
#include <chrono>
#include <cstdarg>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace hue {

// Raised by commands; the shell turns it into a Tcl error.
struct Error : std::runtime_error {
  explicit Error(const std::string& s) : std::runtime_error(s) {}
};

std::string strf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Messages look like: [INFO GPL-0003] text
void info(const char* tag, int id, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
void warn(const char* tag, int id, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
[[noreturn]] void fail(const char* tag, int id, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
// Plain report line (a newline is appended).
void out(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void outRaw(const std::string& s);

void setLogFile(const std::string& path, bool append = false);
void setQuiet(bool q);
// Capture everything printed (used by "redirect" and by the web console).
void pushCapture(std::string* s);
void popCapture();
int warningCount();

// Flat metric store, written with write_metrics.
void metric(const std::string& name, double v);
void metric(const std::string& name, const std::string& v);
const std::map<std::string, std::string>& metrics();

class Timer {
 public:
  Timer() { reset(); }
  void reset() { t0_ = std::chrono::steady_clock::now(); }
  double sec() const {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count();
  }

 private:
  std::chrono::steady_clock::time_point t0_;
};
double peakMemMB();

std::vector<std::string> splitWs(const std::string& s);
bool globMatch(const char* pat, const char* str);
inline bool globMatch(const std::string& p, const std::string& s) { return globMatch(p.c_str(), s.c_str()); }
inline bool hasGlob(const std::string& s) { return s.find_first_of("*?") != std::string::npos; }
std::string readFile(const std::string& path);  // understands .gz when gzip is installed

}  // namespace hue

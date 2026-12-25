#include "util/log.h"

#include <sys/resource.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>

namespace hue {

static FILE* g_log = nullptr;
static bool g_quiet = false;
static int g_warn = 0;
static std::vector<std::string*> g_cap;
static std::map<std::string, std::string> g_metrics;
static std::mutex g_mu;
static std::map<std::string, int> g_msgCount;

static std::string vstrf(const char* fmt, va_list ap) {
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(nullptr, 0, fmt, ap2);
  va_end(ap2);
  std::string s(n > 0 ? n : 0, '\0');
  if (n > 0) vsnprintf(&s[0], n + 1, fmt, ap);
  return s;
}

std::string strf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::string s = vstrf(fmt, ap);
  va_end(ap);
  return s;
}

void outRaw(const std::string& s) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_cap.empty()) {
    *g_cap.back() += s;
    return;
  }
  if (!g_quiet) { fwrite(s.data(), 1, s.size(), stdout); fflush(stdout); }
  if (g_log) { fwrite(s.data(), 1, s.size(), g_log); fflush(g_log); }
}

void out(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::string s = vstrf(fmt, ap);
  va_end(ap);
  outRaw(s + "\n");
}

void info(const char* tag, int id, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::string s = vstrf(fmt, ap);
  va_end(ap);
  outRaw(strf("[INFO %s-%04d] ", tag, id) + s + "\n");
}

void warn(const char* tag, int id, const char* fmt, ...) {
  std::string key = strf("%s-%04d", tag, id);
  int n;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    n = ++g_msgCount[key];
    g_warn++;
  }
  if (n > 20) return;  // keep logs readable
  va_list ap;
  va_start(ap, fmt);
  std::string s = vstrf(fmt, ap);
  va_end(ap);
  outRaw("[WARNING " + key + "] " + s + "\n");
  if (n == 20) outRaw("[WARNING " + key + "] further messages of this type are suppressed\n");
}

void fail(const char* tag, int id, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::string s = vstrf(fmt, ap);
  va_end(ap);
  throw Error(strf("[ERROR %s-%04d] ", tag, id) + s);
}

int warningCount() { return g_warn; }

void setLogFile(const std::string& path, bool append) {
  if (g_log) { fclose(g_log); g_log = nullptr; }
  if (path.empty()) return;
  g_log = fopen(path.c_str(), append ? "a" : "w");
  if (!g_log) throw Error("cannot open log file " + path);
}
void setQuiet(bool q) { g_quiet = q; }
void pushCapture(std::string* s) { g_cap.push_back(s); }
void popCapture() { if (!g_cap.empty()) g_cap.pop_back(); }

void metric(const std::string& name, double v) {
  char b[64];
  snprintf(b, sizeof b, "%.10g", v);
  g_metrics[name] = b;
}
void metric(const std::string& name, const std::string& v) { g_metrics[name] = "\"" + v + "\""; }
const std::map<std::string, std::string>& metrics() { return g_metrics; }

double peakMemMB() {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_maxrss / 1024.0;
}

std::vector<std::string> splitWs(const std::string& s) {
  std::vector<std::string> v;
  size_t i = 0, n = s.size();
  while (i < n) {
    while (i < n && isspace((unsigned char)s[i])) i++;
    size_t j = i;
    while (j < n && !isspace((unsigned char)s[j])) j++;
    if (j > i) v.push_back(s.substr(i, j - i));
    i = j;
  }
  return v;
}

bool globMatch(const char* p, const char* s) {
  const char *star = nullptr, *ss = nullptr;
  while (*s) {
    if (*p == '\\' && p[1]) {
      if (p[1] == *s) { p += 2; s++; continue; }
    } else if (*p == '*') {
      star = p++;
      ss = s;
      continue;
    } else if (*p == '?' || *p == *s) {
      p++; s++;
      continue;
    }
    if (star) { p = star + 1; s = ++ss; continue; }
    return false;
  }
  while (*p == '*') p++;
  return !*p;
}

std::string readFile(const std::string& path) {
  if (path.size() > 3 && path.compare(path.size() - 3, 3, ".gz") == 0) {
    std::string q = "'";
    for (char c : path) { if (c == '\'') q += "'\\''"; else q += c; }
    q += "'";
    FILE* f = popen(("gzip -dc " + q).c_str(), "r");
    if (!f) throw Error("cannot run gzip for " + path);
    std::string s;
    char buf[1 << 16];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    if (pclose(f) != 0) throw Error("cannot read " + path);
    return s;
  }
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) throw Error("cannot open file " + path);
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  std::string s;
  if (sz > 0) {
    s.resize(sz);
    size_t n = fread(&s[0], 1, sz, f);
    s.resize(n);
  }
  fclose(f);
  return s;
}

}  // namespace hue

// HuePnR - whitespace tokenizer shared by the LEF and DEF readers.
#pragma once
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include "util/log.h"

namespace hue {

class Lexer {
 public:
  Lexer(std::string text, std::string file, const char* tag)
      : buf_(std::move(text)), file_(std::move(file)), tag_(tag) {
    p_ = buf_.data();
    e_ = p_ + buf_.size();
  }
  bool eof() {
    if (has_) return false;
    skip();
    return p_ >= e_;
  }
  // Next token; empty at end of file.
  std::string_view next() {
    if (has_) { has_ = false; return tok_; }
    skip();
    if (p_ >= e_) return {};
    if (*p_ == '"') {
      const char* s = ++p_;
      while (p_ < e_ && *p_ != '"') { if (*p_ == '\n') line_++; p_++; }
      std::string_view v(s, p_ - s);
      if (p_ < e_) p_++;
      quoted_ = true;
      return v;
    }
    quoted_ = false;
    const char* s = p_;
    if (*p_ == ';' || *p_ == '(' || *p_ == ')') { p_++; return std::string_view(s, 1); }
    while (p_ < e_ && !isspace((unsigned char)*p_)) {
      if (*p_ == ';' && (p_ + 1 >= e_ || isspace((unsigned char)p_[1]))) break;
      p_++;
    }
    return std::string_view(s, p_ - s);
  }
  std::string_view peek() {
    if (!has_) { tok_ = next(); has_ = true; }
    return tok_;
  }
  bool accept(const char* w) {
    if (peek() == w) { has_ = false; return true; }
    return false;
  }
  void expect(const char* w) {
    std::string_view t = next();
    if (t != w) err(std::string("expected '") + w + "' but found '" + std::string(t) + "'");
  }
  std::string str() {
    std::string_view t = next();
    if (t.empty() && !quoted_) err("unexpected end of file");
    return std::string(t);
  }
  double num() {
    std::string_view t = next();
    if (t.empty()) err("unexpected end of file, a number was expected");
    char b[64];
    size_t n = std::min(t.size(), sizeof(b) - 1);
    memcpy(b, t.data(), n);
    b[n] = 0;
    char* end;
    double v = strtod(b, &end);
    if (end == b) err("expected a number but found '" + std::string(t) + "'");
    return v;
  }
  long integer() {
    double v = num();
    return (long)(v < 0 ? v - 0.5 : v + 0.5);
  }
  bool isNum() {
    std::string_view t = peek();
    if (t.empty()) return false;
    char c = t[0];
    if (isdigit((unsigned char)c)) return true;
    return (c == '-' || c == '+' || c == '.') && t.size() > 1 && (isdigit((unsigned char)t[1]) || t[1] == '.');
  }
  // Skip to and past the next ';'.
  void skipStmt() {
    for (;;) {
      std::string_view t = next();
      if (t == ";" || (t.empty() && eof())) return;
    }
  }
  int line() const { return line_; }
  [[noreturn]] void err(const std::string& m) {
    throw Error(strf("[ERROR %s-0001] %s:%d: %s", tag_, file_.c_str(), line_, m.c_str()));
  }

 private:
  void skip() {
    for (;;) {
      while (p_ < e_ && isspace((unsigned char)*p_)) { if (*p_ == '\n') line_++; p_++; }
      if (p_ < e_ && *p_ == '#') { while (p_ < e_ && *p_ != '\n') p_++; continue; }
      return;
    }
  }
  std::string buf_, file_;
  const char* tag_;
  const char *p_, *e_;
  int line_ = 1;
  bool has_ = false, quoted_ = false;
  std::string_view tok_;
};

}  // namespace hue

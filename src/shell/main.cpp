// HuePnR - an open source place and route tool. Program entry.
#include <tcl.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "shell/shell.h"
#include "util/log.h"
#include "util/parallel.h"

#ifndef HUEPNR_VERSION
#define HUEPNR_VERSION "0.1.0"
#endif

using namespace hue;

static void usageText() {
  printf(
      "usage: huepnr [options] [script.tcl] [script args]\n"
      "  -exit            leave when the script is done\n"
      "  -threads n       number of threads (default: all cores)\n"
      "  -log file        copy all messages to a file\n"
      "  -c command       run a Tcl command\n"
      "  -version         print the version\n"
      "  -help            print this text\n"
      "Inside the shell: help, help <pattern>\n");
}

static int runScript(const char* file) {
  Tcl_Interp* ip = app().tcl;
  int rc = Tcl_EvalFile(ip, file);
  if (rc != TCL_OK) {
    outRaw(std::string("Error: ") + Tcl_GetStringResult(ip) + "\n");
    const char* ei = Tcl_GetVar(ip, "errorInfo", TCL_GLOBAL_ONLY);
    if (ei && strstr(ei, "\n")) outRaw(std::string(ei) + "\n");
    return 1;
  }
  return 0;
}

static void repl() {
  Tcl_Interp* ip = app().tcl;
  bool tty = isatty(0);
  std::string buf, line;
  for (;;) {
    if (tty) { fputs(buf.empty() ? "huepnr> " : "> ", stdout); fflush(stdout); }
    line.clear();
    int ch;
    while ((ch = getchar()) != EOF && ch != '\n') line += (char)ch;
    if (ch == EOF && line.empty()) { if (tty) printf("\n"); break; }
    buf += line + "\n";
    if (!Tcl_CommandComplete(buf.c_str()) && ch != EOF) continue;
    int rc = Tcl_RecordAndEval(ip, buf.c_str(), TCL_EVAL_GLOBAL);
    const char* r = Tcl_GetStringResult(ip);
    if (rc != TCL_OK) outRaw(std::string("Error: ") + r + "\n");
    else if (*r) outRaw(std::string(r) + "\n");
    buf.clear();
  }
}

int main(int argc, char** argv) {
  bool doExit = false;
  std::string script, command;
  std::vector<std::string> rest;
  int threads = 0;
  for (int i = 1; i < argc; i++) {
    std::string s = argv[i];
    if (script.empty() && s.size() > 1 && s[0] == '-') {
      auto next = [&]() -> std::string { if (i + 1 >= argc) { fprintf(stderr, "option %s needs a value\n", s.c_str()); exit(2); } return argv[++i]; };
      if (s == "-exit") doExit = true;
      else if (s == "-threads") { std::string v = next(); threads = v == "max" ? 0 : atoi(v.c_str()); }
      else if (s == "-log") setLogFile(next());
      else if (s == "-c") command += next() + "\n";
      else if (s == "-version" || s == "--version") { printf("huepnr %s\n", HUEPNR_VERSION); return 0; }
      else if (s == "-help" || s == "--help" || s == "-h") { usageText(); return 0; }
      else if (s == "-no_init" || s == "-no_splash") {}
      else { fprintf(stderr, "unknown option %s\n", s.c_str()); usageText(); return 2; }
    } else if (script.empty()) script = s;
    else rest.push_back(s);
  }
  setThreadCount(threads);
  Tcl_FindExecutable(argv[0]);
  Tcl_Interp* ip = Tcl_CreateInterp();
  app().tcl = ip;
  // A static binary may run on a machine without the Tcl script library. The shell works without it.
  if (Tcl_Init(ip) != TCL_OK) Tcl_ResetResult(ip);
  Tcl_SetVar(ip, "tcl_interactive", isatty(0) && !doExit ? "1" : "0", TCL_GLOBAL_ONLY);
  std::vector<std::string> av = rest;
  std::string merged = tclMerge(av);
  Tcl_SetVar(ip, "argv", merged.c_str(), TCL_GLOBAL_ONLY);
  Tcl_SetVar(ip, "argv0", script.empty() ? argv[0] : script.c_str(), TCL_GLOBAL_ONLY);
  Tcl_SetVar(ip, "argc", std::to_string(av.size()).c_str(), TCL_GLOBAL_ONLY);
  try { registerAll(); } catch (const std::exception& e) { fprintf(stderr, "%s\n", e.what()); return 1; }
  if (script.empty() && command.empty()) printf("HuePnR %s - open source place and route. Type \"help\" for commands.\n", HUEPNR_VERSION);
  int rc = 0;
  if (!command.empty()) {
    std::string r;
    if (!evalScript(command, r)) { outRaw("Error: " + r + "\n"); rc = 1; }
    else if (!r.empty()) outRaw(r + "\n");
  }
  if (rc == 0 && !script.empty()) rc = runScript(script.c_str());
  if (doExit || (!command.empty() && script.empty())) { fflush(stdout); _exit(rc); }
  repl();
  fflush(stdout);
  _exit(0);
}

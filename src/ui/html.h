// HuePnR - layout viewer: one HTML file with the design and the page that shows it.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "db/db.h"
#include "grt/grt.h"
#include "sta/sta.h"

namespace hue {

struct HtmlOptions {
  std::string file;
  std::string page;    // use this page instead of the built-in one (for work on the viewer)
  std::string title;
  int paths = 50;      // per check
  const std::map<std::string, std::vector<float>>* ir = nullptr;  // V per instance, by supply net
};

// Returns the size of the file in bytes.
size_t writeHtml(Db& db, Sta& sta, const GlobalRouter& grt, const HtmlOptions& o);

// Raw data to a zlib stream, and the text form used inside the page.
std::string zlibPack(const std::string& s);
std::string base64(const std::string& s);

}  // namespace hue

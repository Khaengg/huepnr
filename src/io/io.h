// HuePnR - file readers and writers.
#pragma once
#include <string>
#include <vector>

#include "db/db.h"

namespace hue {

void readLef(Db& db, const std::string& file);

void readDef(Db& db, const std::string& file, bool floorplanOnly);
void writeDef(const Db& db, const std::string& file);

// Reads gate-level Verilog modules into a parse cache; linkDesign flattens the top module into the Db.
void readVerilog(const std::string& file);
void linkDesign(Db& db, const std::string& top);
void clearVerilog();
void writeVerilog(const Db& db, const std::string& file, bool powerPins, const std::vector<std::string>& dropCells);

// masters: CDL files of the library cells, they give the pin order.
void writeCdl(const Db& db, const std::string& file, const std::vector<std::string>& masters, bool fillers);

struct GdsOptions {
  std::vector<std::string> cellFiles;  // library GDS files merged into the output
  std::string mapFile;                 // "layer purposes gdsLayer gdsType" lines
};
void writeGds(const Db& db, const std::string& file, const GdsOptions& opt);

void writeGuides(const Db& db, const std::string& file);
void readGuides(Db& db, const std::string& file);

}  // namespace hue

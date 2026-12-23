#include "config.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "util.h"

namespace {

bool extractValue(const std::string& content, const std::string& key, std::string& out) {
  std::string needle = "\"" + key + "\"";
  size_t pos = content.find(needle);
  if (pos == std::string::npos) return false;
  pos = content.find(':', pos + needle.size());
  if (pos == std::string::npos) return false;
  ++pos;
  while (pos < content.size() && (content[pos] == ' ' || content[pos] == '\t' || content[pos] == '\r' ||
                                  content[pos] == '\n')) {
    ++pos;
  }
  if (pos >= content.size()) return false;
  if (content[pos] == '"') {
    ++pos;
    std::string v;
    while (pos < content.size() && content[pos] != '"') {
      if (content[pos] == '\\' && pos + 1 < content.size()) {
        char c = content[++pos];
        if (c == 'n') v.push_back('\n');
        else if (c == 't') v.push_back('\t');
        else v.push_back(c);
      } else {
        v.push_back(content[pos]);
      }
      ++pos;
    }
    out = v;
    return true;
  }
  size_t end = pos;
  while (end < content.size() && content[end] != ',' && content[end] != '}' && content[end] != '\n' &&
         content[end] != '\r') {
    ++end;
  }
  out = util::trim(content.substr(pos, end - pos));
  return !out.empty();
}

std::string jsonEscape(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '"' || c == '\\') out.push_back('\\');
    if (c == '\n') out += "\\n";
    else out.push_back(c);
  }
  return out;
}

}  // namespace

std::string configPath() {
  return util::wideToUtf8((std::filesystem::path(util::exeDir()) / "config.json").wstring());
}

Config loadConfig() {
  Config cfg;
  std::filesystem::path exeCfg(util::utf8ToWide(configPath()));
  std::filesystem::path cwdCfg = std::filesystem::current_path() / "config.json";
  std::filesystem::path path;
  std::error_code ec;
  if (std::filesystem::exists(exeCfg, ec)) path = exeCfg;
  else if (std::filesystem::exists(cwdCfg, ec)) path = cwdCfg;
  if (path.empty()) return cfg;
  std::ifstream f(path);
  if (!f) return cfg;
  std::stringstream ss;
  ss << f.rdbuf();
  std::string content = ss.str();
  std::string v;
  if (extractValue(content, "backend", v)) cfg.backend = util::lower(v);
  if (extractValue(content, "sourceMode", v)) cfg.sourceMode = util::lower(v);
  if (extractValue(content, "gpuLayers", v)) cfg.gpuLayers = std::atoi(v.c_str());
  if (extractValue(content, "ctxSize", v)) cfg.ctxSize = std::clamp(std::atoi(v.c_str()), 512, 8192);
  if (extractValue(content, "pollIntervalMs", v)) cfg.pollIntervalMs = std::clamp(std::atoi(v.c_str()), 100, 5000);
  if (extractValue(content, "debounceMs", v)) cfg.debounceMs = std::clamp(std::atoi(v.c_str()), 0, 3000);
  if (extractValue(content, "windowX", v)) cfg.windowX = std::atoi(v.c_str());
  if (extractValue(content, "windowY", v)) cfg.windowY = std::atoi(v.c_str());
  if (extractValue(content, "windowW", v)) cfg.windowW = std::clamp(std::atoi(v.c_str()), 380, 4000);
  if (extractValue(content, "windowH", v)) cfg.windowH = std::clamp(std::atoi(v.c_str()), 220, 3000);
  if (extractValue(content, "showTimings", v)) cfg.showTimings = (v == "true" || v == "1");
  if (extractValue(content, "modelsDir", v)) cfg.modelsDir = v;
  if (cfg.backend != "llm" && cfg.backend != "nllb") cfg.backend = "llm";
  if (cfg.sourceMode != "auto" && cfg.sourceMode != "asian" && cfg.sourceMode != "euro" &&
      cfg.sourceMode != "ja" && cfg.sourceMode != "ko" && cfg.sourceMode != "zh" && cfg.sourceMode != "fr" &&
      cfg.sourceMode != "de" && cfg.sourceMode != "es") {
    cfg.sourceMode = "auto";
  }
  return cfg;
}

bool saveConfig(const Config& cfg) {
  std::ofstream f(std::filesystem::path(util::utf8ToWide(configPath())));
  if (!f) return false;
  f << "{\n";
  f << "  \"backend\": \"" << jsonEscape(cfg.backend) << "\",\n";
  f << "  \"sourceMode\": \"" << jsonEscape(cfg.sourceMode) << "\",\n";
  f << "  \"gpuLayers\": " << cfg.gpuLayers << ",\n";
  f << "  \"ctxSize\": " << cfg.ctxSize << ",\n";
  f << "  \"pollIntervalMs\": " << cfg.pollIntervalMs << ",\n";
  f << "  \"debounceMs\": " << cfg.debounceMs << ",\n";
  f << "  \"windowX\": " << cfg.windowX << ",\n";
  f << "  \"windowY\": " << cfg.windowY << ",\n";
  f << "  \"windowW\": " << cfg.windowW << ",\n";
  f << "  \"windowH\": " << cfg.windowH << ",\n";
  f << "  \"showTimings\": " << (cfg.showTimings ? "true" : "false") << ",\n";
  f << "  \"modelsDir\": \"" << jsonEscape(cfg.modelsDir) << "\"\n";
  f << "}\n";
  return true;
}

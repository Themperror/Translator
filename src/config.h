#pragma once

#include <string>

struct Config {
  std::string backend = "llm";   // "llm" or "nllb"
  std::string sourceMode = "auto";  // "auto", "ja", "ko", "zh"
  int gpuLayers = -1;            // -1 = all layers on GPU if available
  int ctxSize = 2048;
  int pollIntervalMs = 350;
  int debounceMs = 200;
  int windowX = -1;
  int windowY = -1;
  int windowW = 680;
  int windowH = 420;
  bool showTimings = true;
  std::string modelsDir;
};

Config loadConfig();
bool saveConfig(const Config& cfg);
std::string configPath();

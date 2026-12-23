#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#include "window.h"

struct PipelineOptions {
  std::string modelsDir;
  std::string backend = "llm";      // "llm" or "nllb"
  std::string sourceMode = "auto";  // "auto", "ja", "ko", "zh"
  int gpuLayers = -1;
  int ctxSize = 2048;
  int pollIntervalMs = 350;
  bool showTimings = true;
};

struct PipelineResult {
  uint64_t generation = 0;
  std::vector<OverlayItem> items;
  std::string status;
  std::string backendLabel;
  std::string sourceLabel;
  bool busy = false;
};

class Pipeline {
 public:
  Pipeline();
  ~Pipeline();
  Pipeline(const Pipeline&) = delete;
  Pipeline& operator=(const Pipeline&) = delete;

  bool start(const PipelineOptions& options, std::function<void()> notify);
  void stop();

  void setRegion(const Rect& region, bool force);
  void requestRefresh();
  void setPaused(bool paused);
  void setBackend(const std::string& backend);
  void setSourceMode(const std::string& sourceMode);
  void setShowTimings(bool show);
  bool pollResult(PipelineResult& out);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "image.h"
#include "lang.h"

struct OcrLine {
  Rect box;  // coordinates in the captured image
  std::string text;
  float confidence = 0.0f;
  Script script = Script::Unknown;
};

struct OcrResult {
  std::vector<OcrLine> lines;
  double detMs = 0.0;
  double recMs = 0.0;
  std::string error;
};

struct PpOcrImpl;

class PpOcr {
 public:
  PpOcr();
  ~PpOcr();
  PpOcr(const PpOcr&) = delete;
  PpOcr& operator=(const PpOcr&) = delete;

  bool load(const std::string& modelsDir, std::string& err);
  bool loaded() const;
  OcrResult recognize(const Image& image, const std::string& sourceMode);

 private:
  std::unique_ptr<PpOcrImpl> impl_;
};

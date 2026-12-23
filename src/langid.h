#pragma once

#include <memory>
#include <string>

struct LangDetection {
  std::string code;
  float confidence = 0.0f;
};

class LangId {
 public:
  LangId();
  ~LangId();
  LangId(const LangId&) = delete;
  LangId& operator=(const LangId&) = delete;

  bool load(const std::string& modelsDir, std::string& err);
  bool modelLoaded() const;
  // Returns an ISO 639-1 style code ("en", "fr", "de", "es", ...).
  std::string detect(const std::string& text) const;
  LangDetection detectDetailed(const std::string& text) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

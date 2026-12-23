#pragma once

#include <string>
#include <vector>

class ITranslator {
 public:
  virtual ~ITranslator() = default;
  virtual const char* name() const = 0;
  virtual std::string device() const { return ""; }
  virtual bool load(const std::string& modelsDir, std::string& err) = 0;
  // sourceLangs: one code per text ("ja", "ko", "zh", "en"); target is English.
  virtual std::vector<std::string> translate(const std::vector<std::string>& texts,
                                             const std::vector<std::string>& sourceLangs) = 0;
};

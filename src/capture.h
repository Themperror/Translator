#pragma once

#include <memory>
#include <string>

#include "image.h"

struct WgcState;

class ScreenCapture {
 public:
  ScreenCapture();
  ~ScreenCapture();
  ScreenCapture(const ScreenCapture&) = delete;
  ScreenCapture& operator=(const ScreenCapture&) = delete;

  // Captures the given screen rectangle (physical pixels). The rectangle should
  // lie on a single monitor. On success `out` has exactly w x h pixels.
  bool capture(int x, int y, int w, int h, Image& out, std::string& err);
  void reset();

 private:
  bool captureWgc(int x, int y, int w, int h, Image& out, std::string& err);
  bool captureGdi(int x, int y, int w, int h, Image& out, std::string& err);
  bool tryInitWgc(int x, int y, int w, int h, std::string& err);

  std::shared_ptr<WgcState> wgc_;
  void* monitor_ = nullptr;
  int monLeft_ = 0, monTop_ = 0, monW_ = 0, monH_ = 0;
  bool wgcUnavailable_ = false;
};

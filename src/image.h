#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct Image {
  int width = 0;
  int height = 0;
  // BGRA, 4 bytes per pixel, top-down.
  std::vector<uint8_t> bgra;

  bool empty() const { return width <= 0 || height <= 0 || bgra.empty(); }
  void resize(int w, int h) {
    width = w;
    height = h;
    bgra.assign((size_t)w * (size_t)h * 4, 0);
  }
  const uint8_t* pixel(int x, int y) const { return &bgra[((size_t)y * width + x) * 4]; }
  uint8_t* pixel(int x, int y) { return &bgra[((size_t)y * width + x) * 4]; }
};

struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
  bool empty() const { return w <= 0 || h <= 0; }
  bool operator==(const Rect& o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
  bool operator!=(const Rect& o) const { return !(*this == o); }
};

Image cropImage(const Image& src, int x, int y, int w, int h);
bool loadImageFile(const std::wstring& path, Image& out, std::string& err);
void sampleAverageColor(const Image& img, int x, int y, int w, int h, uint8_t& r, uint8_t& g, uint8_t& b);

#include "image.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

#include "util.h"

using Microsoft::WRL::ComPtr;

Image cropImage(const Image& src, int x, int y, int w, int h) {
  Image out;
  if (src.empty() || w <= 0 || h <= 0) return out;
  int x0 = std::clamp(x, 0, src.width);
  int y0 = std::clamp(y, 0, src.height);
  int x1 = std::clamp(x + w, 0, src.width);
  int y1 = std::clamp(y + h, 0, src.height);
  if (x1 <= x0 || y1 <= y0) return out;
  out.resize(x1 - x0, y1 - y0);
  for (int row = 0; row < out.height; ++row) {
    std::memcpy(out.pixel(0, row), src.pixel(x0, y0 + row), (size_t)out.width * 4);
  }
  return out;
}

bool loadImageFile(const std::wstring& path, Image& out, std::string& err) {
  // Keep COM initialized for the process lifetime; WIC objects must not be
  // released after CoUninitialize.
  HRESULT initHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(initHr) && initHr != RPC_E_CHANGED_MODE) {
    err = "CoInitializeEx failed";
    return false;
  }
  HRESULT hr = S_OK;
  ComPtr<IWICImagingFactory> factory;
  hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(hr)) {
    err = "WIC factory creation failed";
    return false;
  }
  ComPtr<IWICBitmapDecoder> decoder;
  hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf());
  if (FAILED(hr)) {
    err = "cannot open image file";
    return false;
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, frame.GetAddressOf());
  if (FAILED(hr)) {
    err = "cannot decode image frame";
    return false;
  }
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  ComPtr<IWICFormatConverter> conv;
  hr = factory->CreateFormatConverter(conv.GetAddressOf());
  if (FAILED(hr)) {
    err = "cannot create WIC converter";
    return false;
  }
  hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
  if (FAILED(hr)) {
    err = "WIC format conversion failed";
    return false;
  }
  out.resize((int)w, (int)h);
  hr = conv->CopyPixels(nullptr, w * 4, (UINT)out.bgra.size(), out.bgra.data());
  if (FAILED(hr)) {
    err = "WIC pixel copy failed";
    return false;
  }
  return true;
}

void sampleAverageColor(const Image& img, int x, int y, int w, int h, uint8_t& r, uint8_t& g, uint8_t& b) {
  r = g = b = 0;
  if (img.empty()) return;
  int x0 = std::clamp(x, 0, img.width);
  int y0 = std::clamp(y, 0, img.height);
  int x1 = std::clamp(x + w, 0, img.width);
  int y1 = std::clamp(y + h, 0, img.height);
  if (x1 <= x0 || y1 <= y0) return;
  uint64_t sb = 0, sg = 0, sr = 0, n = 0;
  int step = std::max(1, std::min(x1 - x0, y1 - y0) / 16);
  for (int yy = y0; yy < y1; yy += step) {
    for (int xx = x0; xx < x1; xx += step) {
      const uint8_t* p = img.pixel(xx, yy);
      sb += p[0];
      sg += p[1];
      sr += p[2];
      ++n;
    }
  }
  if (n) {
    b = (uint8_t)(sb / n);
    g = (uint8_t)(sg / n);
    r = (uint8_t)(sr / n);
  }
}

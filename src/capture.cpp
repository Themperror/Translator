#include "capture.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <unknwn.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <Windows.Graphics.Capture.Interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "util.h"

namespace {

using winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool;
using winrt::Windows::Graphics::Capture::GraphicsCaptureItem;
using winrt::Windows::Graphics::Capture::GraphicsCaptureSession;
using winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
using winrt::Windows::Graphics::DirectX::DirectXPixelFormat;

}  // namespace

struct WgcState {
  IDirect3DDevice device{nullptr};
  GraphicsCaptureItem item{nullptr};
  Direct3D11CaptureFramePool framePool{nullptr};
  GraphicsCaptureSession session{nullptr};
  winrt::event_token frameToken{};
  bool hasToken = false;
  winrt::com_ptr<ID3D11Device> d3dDevice;
  winrt::com_ptr<ID3D11DeviceContext> context;
  winrt::com_ptr<ID3D11Texture2D> staging;

  int width = 0;
  int height = 0;

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<uint8_t> latest;
  uint64_t seq = 0;
  bool closed = false;

  ~WgcState() { close(); }

  void close() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      closed = true;
    }
    cv.notify_all();
    try {
      if (framePool) {
        if (hasToken) framePool.FrameArrived(frameToken);
        framePool.Close();
      }
      if (session) session.Close();
    } catch (...) {
    }
    framePool = nullptr;
    session = nullptr;
    item = nullptr;
    device = nullptr;
  }
};

ScreenCapture::ScreenCapture() = default;
ScreenCapture::~ScreenCapture() { reset(); }

void ScreenCapture::reset() {
  if (wgc_) {
    wgc_->close();
    wgc_.reset();
  }
  monitor_ = nullptr;
}

bool ScreenCapture::tryInitWgc(int x, int y, int w, int h, std::string& err) {
  (void)w;
  (void)h;
  try {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    if (!GraphicsCaptureSession::IsSupported()) {
      err = "Windows Graphics Capture is not supported";
      return false;
    }
    POINT pt{x, y};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
      err = "GetMonitorInfo failed";
      return false;
    }
    auto st = std::make_shared<WgcState>();
    st->width = mi.rcMonitor.right - mi.rcMonitor.left;
    st->height = mi.rcMonitor.bottom - mi.rcMonitor.top;

    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                      D3D11_SDK_VERSION, st->d3dDevice.put(), nullptr, st->context.put());
    if (!st->d3dDevice || !st->context) {
      err = "D3D11CreateDevice failed";
      return false;
    }
    auto dxgiDevice = st->d3dDevice.as<IDXGIDevice>();
    winrt::com_ptr<IInspectable> inspectable;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.get(), inspectable.put()));
    st->device = inspectable.as<IDirect3DDevice>();

    auto interop = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    winrt::check_hresult(interop->CreateForMonitor(
        mon, winrt::guid_of<winrt::Windows::Graphics::Capture::IGraphicsCaptureItem>(), winrt::put_abi(st->item)));

    const auto size = st->item.Size();
    st->framePool = Direct3D11CaptureFramePool::CreateFreeThreaded(
        st->device, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
    st->session = st->framePool.CreateCaptureSession(st->item);
    st->session.IsCursorCaptureEnabled(false);

    std::weak_ptr<WgcState> weak = st;
    st->frameToken = st->framePool.FrameArrived(
        [weak](Direct3D11CaptureFramePool const& sender, winrt::Windows::Foundation::IInspectable const&) {
          auto state = weak.lock();
          if (!state) return;
          try {
            auto frame = sender.TryGetNextFrame();
            if (!frame) return;
            auto surface = frame.Surface();
            auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            winrt::com_ptr<ID3D11Texture2D> texture;
            if (FAILED(access->GetInterface(IID_PPV_ARGS(texture.put())))) {
              frame.Close();
              return;
            }
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            if (!state->staging) {
              D3D11_TEXTURE2D_DESC sd{};
              sd.Width = desc.Width;
              sd.Height = desc.Height;
              sd.MipLevels = 1;
              sd.ArraySize = 1;
              sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
              sd.SampleDesc.Count = 1;
              sd.Usage = D3D11_USAGE_STAGING;
              sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
              state->d3dDevice->CreateTexture2D(&sd, nullptr, state->staging.put());
            }
            if (state->staging) {
              state->context->CopyResource(state->staging.get(), texture.get());
              D3D11_MAPPED_SUBRESOURCE mapped{};
              if (SUCCEEDED(state->context->Map(state->staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                const int width = (int)desc.Width;
                const int height = (int)desc.Height;
                std::vector<uint8_t> pixels((size_t)width * (size_t)height * 4);
                for (int row = 0; row < height; ++row) {
                  std::memcpy(pixels.data() + (size_t)row * width * 4,
                              (const uint8_t*)mapped.pData + (size_t)row * mapped.RowPitch, (size_t)width * 4);
                }
                state->context->Unmap(state->staging.get(), 0);
                {
                  std::lock_guard<std::mutex> lock(state->mutex);
                  state->latest.swap(pixels);
                  ++state->seq;
                }
                state->cv.notify_all();
              }
            }
            frame.Close();
          } catch (...) {
          }
        });
    st->hasToken = true;
    st->session.StartCapture();
    wgc_ = st;
    monitor_ = mon;
    monLeft_ = mi.rcMonitor.left;
    monTop_ = mi.rcMonitor.top;
    monW_ = st->width;
    monH_ = st->height;
    util::logLine(util::format("WGC capture initialized on monitor %d,%d %dx%d", monLeft_, monTop_, monW_, monH_));
    return true;
  } catch (const std::exception& e) {
    err = std::string("WGC init failed: ") + e.what();
    return false;
  }
}

bool ScreenCapture::captureWgc(int x, int y, int w, int h, Image& out, std::string& err) {
  if (!wgc_) {
    err = "WGC not initialized";
    return false;
  }
  auto st = wgc_;
  std::vector<uint8_t> full;
  {
    std::unique_lock<std::mutex> lock(st->mutex);
    if (st->seq == 0) {
      st->cv.wait_for(lock, std::chrono::milliseconds(1500), [&]() { return st->seq > 0 || st->closed; });
    }
    if (st->latest.empty()) {
      err = "no frame received from Windows Graphics Capture";
      return false;
    }
    full = st->latest;
  }
  Image fullImg;
  fullImg.width = st->width;
  fullImg.height = st->height;
  fullImg.bgra = std::move(full);
  int lx = x - monLeft_;
  int ly = y - monTop_;
  out = cropImage(fullImg, lx, ly, w, h);
  if (out.width != w || out.height != h) {
    err = "capture rectangle is outside the monitor";
    return false;
  }
  return true;
}

bool ScreenCapture::captureGdi(int x, int y, int w, int h, Image& out, std::string& err) {
  if (w <= 0 || h <= 0) {
    err = "invalid capture size";
    return false;
  }
  HDC screen = GetDC(nullptr);
  if (!screen) {
    err = "GetDC failed";
    return false;
  }
  HDC mem = CreateCompatibleDC(screen);
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;  // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!dib || !bits) {
    if (dib) DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    err = "CreateDIBSection failed";
    return false;
  }
  HGDIOBJ old = SelectObject(mem, dib);
  BOOL ok = BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT);
  GdiFlush();
  if (!ok) {
    err = "BitBlt failed";
  } else {
    out.resize(w, h);
    std::memcpy(out.bgra.data(), bits, (size_t)w * (size_t)h * 4);
  }
  SelectObject(mem, old);
  DeleteObject(dib);
  DeleteDC(mem);
  ReleaseDC(nullptr, screen);
  return ok != FALSE;
}

bool ScreenCapture::capture(int x, int y, int w, int h, Image& out, std::string& err) {
  if (w <= 0 || h <= 0) {
    err = "invalid capture rectangle";
    return false;
  }
  if (!wgcUnavailable_) {
    POINT pt{x, y};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    if (!wgc_ || monitor_ != mon) {
      reset();
      if (!tryInitWgc(x, y, w, h, err)) {
        util::logLine("WGC unavailable, falling back to GDI capture: " + err);
        wgcUnavailable_ = true;
      }
    }
    if (wgc_) {
      std::string wgcErr;
      if (captureWgc(x, y, w, h, out, wgcErr)) return true;
      util::logLine("WGC capture failed, trying GDI: " + wgcErr);
    }
  }
  return captureGdi(x, y, w, h, out, err);
}

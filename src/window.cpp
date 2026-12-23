#include "window.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "util.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kClassName[] = L"TranslatorOverlayWindow";

OverlayWindow* g_mouseHookOwner = nullptr;

struct FittedText {
  ComPtr<IDWriteTextLayout> layout;
  float fontSize = 0.0f;
  float height = 0.0f;
  float width = 0.0f;
  bool fits = false;
};

FittedText fitText(IDWriteFactory* dwrite, IDWriteTextFormat* format, const std::wstring& text, float maxW,
                   float maxH, float startSize, float minSize) {
  FittedText result;
  if (!dwrite || !format || text.empty() || maxW < 4.0f || maxH < 4.0f) return result;
  float size = startSize;
  while (size >= minSize - 0.01f) {
    ComPtr<IDWriteTextLayout> layout;
    HRESULT hr = dwrite->CreateTextLayout(text.c_str(), (UINT32)text.size(), format, maxW, 10000.0f, &layout);
    if (FAILED(hr)) return result;
    DWRITE_TEXT_RANGE range{0, (UINT32)text.size()};
    layout->SetFontSize(size, range);
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    result.layout = layout;
    result.fontSize = size;
    result.height = m.height;
    result.width = m.widthIncludingTrailingWhitespace;
    if (m.height <= maxH + 0.5f && m.widthIncludingTrailingWhitespace <= maxW + 1.0f) {
      result.fits = true;
      return result;
    }
    if (size - 0.5f < minSize) break;
    size -= 0.5f;
  }
  return result;
}

D2D1_COLOR_F rgba(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) {
  return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

float luminance(uint8_t r, uint8_t g, uint8_t b) {
  return 0.299f * r + 0.587f * g + 0.114f * b;
}

bool pointInRect(const Rect& r, int x, int y) {
  return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

}  // namespace

struct OverlayWindow::Graphics {
  ComPtr<ID3D11Device> d3d;
  ComPtr<ID3D11DeviceContext> d3dCtx;
  ComPtr<IDXGIFactory2> dxgiFactory;
  ComPtr<IDXGISwapChain1> swapChain;
  ComPtr<IDCompositionDevice> dcomp;
  ComPtr<IDCompositionTarget> dcompTarget;
  ComPtr<IDCompositionVisual> dcompVisual;
  ComPtr<ID2D1Factory1> d2dFactory;
  ComPtr<ID2D1Device> d2dDevice;
  ComPtr<ID2D1DeviceContext> d2dCtx;
  ComPtr<ID2D1Bitmap1> targetBitmap;
  ComPtr<IDWriteFactory> dwrite;
  ComPtr<IDWriteTextFormat> titleFmt;
  ComPtr<IDWriteTextFormat> statusFmt;
  ComPtr<IDWriteTextFormat> buttonFmt;
  ComPtr<IDWriteTextFormat> itemFmt;
  ComPtr<IDWriteTextFormat> cardFmt;
  ComPtr<IDWriteInlineObject> ellipsis;
};

static ComPtr<IDWriteTextFormat> makeFormat(IDWriteFactory* dwrite, float size, DWRITE_FONT_WEIGHT weight,
                                            DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT para,
                                            DWRITE_WORD_WRAPPING wrap) {
  ComPtr<IDWriteTextFormat> fmt;
  if (FAILED(dwrite->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                      DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &fmt))) {
    return nullptr;
  }
  fmt->SetTextAlignment(align);
  fmt->SetParagraphAlignment(para);
  fmt->SetWordWrapping(wrap);
  return fmt;
}

OverlayWindow::~OverlayWindow() {
  destroy();
  shutdownGraphics();
}

bool OverlayWindow::create(HINSTANCE instance, const OverlayCallbacks& callbacks, int x, int y, int w, int h) {
  instance_ = instance;
  callbacks_ = callbacks;

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = staticWndProc;
  wc.hInstance = instance;
  wc.lpszClassName = kClassName;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = nullptr;
  RegisterClassExW(&wc);

  w = std::max(w, 380);
  h = std::max(h, 220);
  // WS_EX_LAYERED + WS_EX_TRANSPARENT is the only reliable cross-process
  // click-through mechanism for top-level windows. The window starts
  // click-through; a low-level mouse hook removes WS_EX_TRANSPARENT while the
  // cursor is over the title bar/frame so dragging, resizing and buttons work.
  hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED |
                              WS_EX_TRANSPARENT,
                          kClassName, L"Translator", WS_POPUP, x, y, w, h, nullptr, nullptr, instance, this);
  if (!hwnd_) return false;
  clickThrough_ = true;
  SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);

  if (std::getenv("TRANSLATOR_DEBUG_VISIBLE") == nullptr) {
    if (!SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE)) {
      util::logLine("SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE) failed");
    }
  }
  g_mouseHookOwner = this;
  mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, lowLevelMouseProc, instance_, 0);
  if (!mouseHook_) util::logLine("SetWindowsHookExW(WH_MOUSE_LL) failed");
  if (!initGraphics()) {
    util::logLine("Overlay graphics initialization failed");
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    return false;
  }
  hotkeyRegistered_ = RegisterHotKey(hwnd_, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'R') != FALSE;
  if (!hotkeyRegistered_) util::logLine("RegisterHotKey(Ctrl+Alt+R) failed");
  return true;
}

void OverlayWindow::show() {
  if (!hwnd_) return;
  ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
  UpdateWindow(hwnd_);
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  clientW_ = rc.right - rc.left;
  clientH_ = rc.bottom - rc.top;
  computeButtons();
  render();
}

void OverlayWindow::destroy() {
  if (mouseHook_) {
    UnhookWindowsHookEx(mouseHook_);
    mouseHook_ = nullptr;
  }
  if (g_mouseHookOwner == this) g_mouseHookOwner = nullptr;
  if (hwnd_) {
    if (hotkeyRegistered_) {
      UnregisterHotKey(hwnd_, 1);
      hotkeyRegistered_ = false;
    }
    HWND h = hwnd_;
    hwnd_ = nullptr;
    DestroyWindow(h);
  }
  shutdownGraphics();
}

void OverlayWindow::setClickThrough(bool clickThrough) {
  if (!hwnd_ || clickThrough_ == clickThrough) return;
  LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
  if (clickThrough) {
    ex |= WS_EX_TRANSPARENT;
  } else {
    ex &= ~((LONG_PTR)WS_EX_TRANSPARENT);
  }
  SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
  clickThrough_ = clickThrough;
}

bool OverlayWindow::isInteractiveScreenPoint(const POINT& screenPt) {
  if (!hwnd_) return false;
  POINT p = screenPt;
  if (!ScreenToClient(hwnd_, &p)) return false;
  RECT rc{};
  if (!GetClientRect(hwnd_, &rc)) return false;
  int W = rc.right - rc.left;
  int H = rc.bottom - rc.top;
  if (p.x < 0 || p.y < 0 || p.x >= W || p.y >= H) return false;
  const int b = border_ + 2;
  if (p.x < b || p.x >= W - b || p.y < b || p.y >= H - b) return true;  // resize frame
  if (p.y < titleH_) return true;                                      // title bar + buttons
  return false;                                                        // transparent content
}

void OverlayWindow::onGlobalMouse(const POINT& screenPt, WPARAM msg) {
  if (!hwnd_ || !IsWindowVisible(hwnd_) || movingOrSizing_) return;
  const bool leftDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
  // While a drag/resize is in progress, keep the current interactivity.
  // A fresh press while click-through is active still needs to become
  // interactive if it lands on the title bar/frame.
  if (leftDown && !(msg == WM_LBUTTONDOWN && clickThrough_)) return;
  const bool interactive = isInteractiveScreenPoint(screenPt);
  setClickThrough(!interactive);
}

LRESULT CALLBACK OverlayWindow::lowLevelMouseProc(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && g_mouseHookOwner) {
    if (wp == WM_MOUSEMOVE || wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN ||
        wp == WM_XBUTTONDOWN) {
      auto* info = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
      g_mouseHookOwner->onGlobalMouse(info->pt, wp);
    }
  }
  return CallNextHookEx(nullptr, code, wp, lp);
}

void OverlayWindow::shutdownGraphics() {
  if (gfx_) {
    delete gfx_;
    gfx_ = nullptr;
  }
}

bool OverlayWindow::initGraphics() {
  gfx_ = new Graphics();
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  clientW_ = std::max(1L, rc.right - rc.left);
  clientH_ = std::max(1L, rc.bottom - rc.top);

  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &gfx_->d3d, nullptr, &gfx_->d3dCtx);
  if (FAILED(hr) || !gfx_->d3d) {
    util::logLine(util::format("D3D11CreateDevice failed: 0x%08X", (unsigned)hr));
    return false;
  }
  auto fail = [&](const char* what, HRESULT code) {
    util::logLine(util::format("%s failed: 0x%08X", what, (unsigned)code));
    return false;
  };
  ComPtr<IDXGIDevice> dxgiDevice;
  hr = gfx_->d3d.As(&dxgiDevice);
  if (FAILED(hr)) return fail("QueryInterface(IDXGIDevice)", hr);
  ComPtr<IDXGIAdapter> adapter;
  hr = dxgiDevice->GetAdapter(&adapter);
  if (FAILED(hr)) return fail("IDXGIDevice::GetAdapter", hr);
  hr = adapter->GetParent(IID_PPV_ARGS(&gfx_->dxgiFactory));
  if (FAILED(hr)) return fail("GetParent(IDXGIFactory2)", hr);

  hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&gfx_->dcomp));
  if (FAILED(hr)) return fail("DCompositionCreateDevice", hr);
  hr = gfx_->dcomp->CreateTargetForHwnd(hwnd_, TRUE, &gfx_->dcompTarget);
  if (FAILED(hr)) return fail("CreateTargetForHwnd", hr);
  hr = gfx_->dcomp->CreateVisual(&gfx_->dcompVisual);
  if (FAILED(hr)) return fail("CreateVisual", hr);

  hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr,
                         reinterpret_cast<void**>(gfx_->d2dFactory.GetAddressOf()));
  if (FAILED(hr)) return fail("D2D1CreateFactory", hr);
  hr = gfx_->d2dFactory->CreateDevice(dxgiDevice.Get(), &gfx_->d2dDevice);
  if (FAILED(hr)) return fail("ID2D1Factory1::CreateDevice", hr);
  hr = gfx_->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &gfx_->d2dCtx);
  if (FAILED(hr)) return fail("CreateDeviceContext", hr);
  hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                           reinterpret_cast<IUnknown**>(gfx_->dwrite.GetAddressOf()));
  if (FAILED(hr)) return fail("DWriteCreateFactory", hr);

  gfx_->titleFmt = makeFormat(gfx_->dwrite.Get(), 16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                              DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_NO_WRAP);
  gfx_->statusFmt = makeFormat(gfx_->dwrite.Get(), 12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                               DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_NO_WRAP);
  gfx_->buttonFmt = makeFormat(gfx_->dwrite.Get(), 12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER,
                               DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_NO_WRAP);
  gfx_->itemFmt = makeFormat(gfx_->dwrite.Get(), 14.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                             DWRITE_PARAGRAPH_ALIGNMENT_NEAR, DWRITE_WORD_WRAPPING_WRAP);
  gfx_->cardFmt = makeFormat(gfx_->dwrite.Get(), 13.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                             DWRITE_PARAGRAPH_ALIGNMENT_NEAR, DWRITE_WORD_WRAPPING_WRAP);
  if (!gfx_->titleFmt || !gfx_->statusFmt || !gfx_->buttonFmt || !gfx_->itemFmt || !gfx_->cardFmt) {
    util::logLine("DirectWrite format creation failed");
    return false;
  }
  if (SUCCEEDED(gfx_->dwrite->CreateEllipsisTrimmingSign(gfx_->statusFmt.Get(), &gfx_->ellipsis))) {
    DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    gfx_->statusFmt->SetTrimming(&trimming, gfx_->ellipsis.Get());
  }

  if (!createSwapChain(clientW_, clientH_)) return false;
  hr = gfx_->dcompVisual->SetContent(gfx_->swapChain.Get());
  if (FAILED(hr)) return fail("IDCompositionVisual::SetContent", hr);
  hr = gfx_->dcompTarget->SetRoot(gfx_->dcompVisual.Get());
  if (FAILED(hr)) return fail("IDCompositionTarget::SetRoot", hr);
  hr = gfx_->dcomp->Commit();
  if (FAILED(hr)) return fail("IDCompositionDevice::Commit", hr);
  computeButtons();
  if (!createTarget()) return false;
  return true;
}

bool OverlayWindow::createSwapChain(int w, int h) {
  if (!gfx_ || !gfx_->dxgiFactory) return false;
  w = std::max(w, 1);
  h = std::max(h, 1);
  DXGI_SWAP_CHAIN_DESC1 desc{};
  desc.Width = (UINT)w;
  desc.Height = (UINT)h;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.Stereo = FALSE;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 2;
  desc.Scaling = DXGI_SCALING_STRETCH;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
  HRESULT hr = gfx_->dxgiFactory->CreateSwapChainForComposition(gfx_->d3d.Get(), &desc, nullptr, &gfx_->swapChain);
  if (FAILED(hr)) {
    util::logLine(util::format("CreateSwapChainForComposition failed: 0x%08X", (unsigned)hr));
    return false;
  }
  return true;
}

void OverlayWindow::releaseTarget() {
  if (!gfx_) return;
  if (gfx_->d2dCtx) gfx_->d2dCtx->SetTarget(nullptr);
  gfx_->targetBitmap.Reset();
}

bool OverlayWindow::createTarget() {
  if (!gfx_ || !gfx_->swapChain || !gfx_->d2dCtx) return false;
  ComPtr<IDXGISurface> surface;
  HRESULT hr = gfx_->swapChain->GetBuffer(0, IID_PPV_ARGS(&surface));
  if (FAILED(hr)) return false;
  D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
      D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
  hr = gfx_->d2dCtx->CreateBitmapFromDxgiSurface(surface.Get(), &props, &gfx_->targetBitmap);
  if (FAILED(hr)) {
    util::logLine(util::format("CreateBitmapFromDxgiSurface failed: 0x%08X", (unsigned)hr));
    return false;
  }
  gfx_->d2dCtx->SetTarget(gfx_->targetBitmap.Get());
  return true;
}

void OverlayWindow::resizeGraphics(int w, int h) {
  if (!gfx_ || w <= 0 || h <= 0) return;
  clientW_ = w;
  clientH_ = h;
  computeButtons();
  if (gfx_->swapChain) {
    releaseTarget();
    HRESULT hr = gfx_->swapChain->ResizeBuffers(0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
      util::logLine(util::format("ResizeBuffers failed: 0x%08X", (unsigned)hr));
      return;
    }
    createTarget();
  }
  render();
}

void OverlayWindow::computeButtons() {
  buttons_.clear();
  float x = (float)clientW_ - 8.0f;
  auto add = [&](ButtonId id, float width, const std::wstring& label) {
    x -= width;
    buttons_.push_back(Button{id, Rect{(int)std::lround(x), 6, (int)width, 24}, label});
    x -= 6.0f;
  };
  add(ButtonId::Close, 28.0f, L"X");
  add(ButtonId::Source, 94.0f, L"Src: " + util::utf8ToWide(view_.sourceLabel));
  add(ButtonId::Backend, 86.0f, util::utf8ToWide(view_.backendLabel));
  add(ButtonId::Refresh, 70.0f, L"Refresh");
}

void OverlayWindow::setView(const FrameView& view) {
  view_ = view;
  computeButtons();
  render();
}

void OverlayWindow::clearItems() {
  view_.items.clear();
  render();
}

Rect OverlayWindow::contentClientRect() const {
  RECT rc{};
  if (hwnd_) GetClientRect(hwnd_, &rc);
  int w = std::max(0, (int)(rc.right - rc.left) - 2 * border_);
  int h = std::max(0, (int)(rc.bottom - rc.top) - titleH_ - border_);
  return Rect{border_, titleH_, w, h};
}

Rect OverlayWindow::contentScreenRect() const {
  Rect rc = contentClientRect();
  POINT p{rc.x, rc.y};
  if (hwnd_) ClientToScreen(hwnd_, &p);
  return Rect{p.x, p.y, rc.w, rc.h};
}

void OverlayWindow::updateRegion() {
  if (callbacks_.onRegionChanged) callbacks_.onRegionChanged(contentScreenRect());
}

void OverlayWindow::render() {
  if (!gfx_ || !gfx_->d2dCtx || !gfx_->targetBitmap || !gfx_->swapChain) return;
  ID2D1DeviceContext* ctx = gfx_->d2dCtx.Get();
  const float W = (float)clientW_;
  const float H = (float)clientH_;
  if (W < 2 || H < 2) return;

  ctx->BeginDraw();
  ctx->SetTransform(D2D1::Matrix3x2F::Identity());
  ctx->Clear(D2D1::ColorF(0, 0, 0, 0));

  auto fillBrush = [&](const D2D1_COLOR_F& c) {
    ComPtr<ID2D1SolidColorBrush> b;
    ctx->CreateSolidColorBrush(c, &b);
    return b;
  };

  const D2D1_COLOR_F accent = D2D1::ColorF(0.30f, 0.76f, 1.0f, 0.92f);
  const D2D1_COLOR_F titleBg = D2D1::ColorF(0.070f, 0.085f, 0.110f, 0.95f);
  const D2D1_COLOR_F textColor = D2D1::ColorF(0.94f, 0.96f, 0.98f, 1.0f);
  const D2D1_COLOR_F dimText = D2D1::ColorF(0.66f, 0.72f, 0.80f, 1.0f);

  // Outer frame
  {
    auto b = fillBrush(accent);
    D2D1_ROUNDED_RECT rr{D2D1::RectF(1.0f, 1.0f, W - 1.0f, H - 1.0f), 10.0f, 10.0f};
    ctx->DrawRoundedRectangle(rr, b.Get(), 2.0f);
  }

  // Title bar
  {
    auto b = fillBrush(titleBg);
    D2D1_ROUNDED_RECT rr{D2D1::RectF(0.0f, 0.0f, W, (float)titleH_), 10.0f, 10.0f};
    ctx->FillRoundedRectangle(rr, b.Get());
    ctx->FillRectangle(D2D1::RectF(0.0f, (float)titleH_ - 10.0f, W, (float)titleH_), b.Get());
    auto line = fillBrush(D2D1::ColorF(0.30f, 0.76f, 1.0f, 0.45f));
    ctx->FillRectangle(D2D1::RectF(0.0f, (float)titleH_ - 1.0f, W, (float)titleH_), line.Get());
  }

  // Title text
  {
    ComPtr<IDWriteTextLayout> layout;
    if (SUCCEEDED(gfx_->dwrite->CreateTextLayout(L"Translator", 10, gfx_->titleFmt.Get(), 90.0f, 24.0f, &layout))) {
      auto b = fillBrush(textColor);
      ctx->DrawTextLayout(D2D1::Point2F(14.0f, 6.0f), layout.Get(), b.Get());
    }
  }

  // Status text
  {
    float buttonsLeft = W - 8.0f;
    for (const auto& btn : buttons_) buttonsLeft = std::min(buttonsLeft, (float)btn.rect.x);
    float statusX = 98.0f;
    float statusW = std::max(0.0f, buttonsLeft - statusX - 8.0f);
    if (statusW > 20.0f && !view_.status.empty()) {
      std::wstring ws = util::utf8ToWide(view_.status);
      ComPtr<IDWriteTextLayout> layout;
      if (SUCCEEDED(gfx_->dwrite->CreateTextLayout(ws.c_str(), (UINT32)ws.size(), gfx_->statusFmt.Get(), statusW,
                                                   24.0f, &layout))) {
        auto b = fillBrush(dimText);
        ctx->DrawTextLayout(D2D1::Point2F(statusX, 6.0f), layout.Get(), b.Get());
      }
    }
  }

  // Buttons
  for (const auto& btn : buttons_) {
    const bool anyPressed = pressed_ || pressedRight_;
    bool hovered = hasHover_ && hoverButton_ == btn.id && !anyPressed;
    bool isPressed = anyPressed && pressedButton_ == btn.id;
    D2D1_COLOR_F bg = D2D1::ColorF(1.0f, 1.0f, 1.0f, isPressed ? 0.24f : (hovered ? 0.16f : 0.07f));
    if (btn.id == ButtonId::Close && (hovered || isPressed)) {
      bg = D2D1::ColorF(0.86f, 0.25f, 0.25f, isPressed ? 0.85f : 0.65f);
    }
    auto b = fillBrush(bg);
    D2D1_ROUNDED_RECT rr{D2D1::RectF((float)btn.rect.x, (float)btn.rect.y,
                                     (float)(btn.rect.x + btn.rect.w), (float)(btn.rect.y + btn.rect.h)),
                         5.0f, 5.0f};
    ctx->FillRoundedRectangle(rr, b.Get());
    ComPtr<IDWriteTextLayout> layout;
    if (SUCCEEDED(gfx_->dwrite->CreateTextLayout(btn.label.c_str(), (UINT32)btn.label.size(), gfx_->buttonFmt.Get(),
                                                 (float)btn.rect.w - 4.0f, (float)btn.rect.h, &layout))) {
      auto tb = fillBrush(textColor);
      ctx->DrawTextLayout(D2D1::Point2F((float)btn.rect.x + 2.0f, (float)btn.rect.y), layout.Get(), tb.Get());
    }
  }

  // Translation overlays
  struct OverflowCard {
    D2D1_RECT_F box;
    std::wstring text;
  };
  std::vector<OverflowCard> overflow;

  const float ox = (float)border_;
  const float oy = (float)titleH_;
  const float contentW = W - 2.0f * border_;
  const float contentH = H - (float)titleH_ - border_;

  for (const auto& item : view_.items) {
    if (item.translation.empty() || item.box.w <= 0 || item.box.h <= 0) continue;
    D2D1_RECT_F box = D2D1::RectF(ox + (float)item.box.x, oy + (float)item.box.y,
                                  ox + (float)(item.box.x + item.box.w), oy + (float)(item.box.y + item.box.h));
    if (box.right > W - border_) box.right = W - border_;
    if (box.bottom > H - border_) box.bottom = H - border_;
    if (box.right - box.left < 8.0f || box.bottom - box.top < 8.0f) continue;

    const float lum = luminance(item.r, item.g, item.b);
    auto cover = fillBrush(rgba(item.r, item.g, item.b, 0.985f));
    D2D1_ROUNDED_RECT rr{box, 4.0f, 4.0f};
    ctx->FillRoundedRectangle(rr, cover.Get());
    auto edge = fillBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f));
    ctx->DrawRoundedRectangle(rr, edge.Get(), 1.0f);

    std::wstring wt = util::utf8ToWide(item.translation);
    float maxW = (box.right - box.left) - 8.0f;
    float maxH = (box.bottom - box.top) - 2.0f;
    float start = std::clamp((box.bottom - box.top) * 0.62f, 10.0f, 24.0f);
    FittedText fit = fitText(gfx_->dwrite.Get(), gfx_->itemFmt.Get(), wt, maxW, maxH, start, 9.0f);
    D2D1_COLOR_F tcol = lum > 150.0f ? D2D1::ColorF(0.06f, 0.07f, 0.09f, 1.0f)
                                     : D2D1::ColorF(0.97f, 0.98f, 0.99f, 1.0f);
    auto tb = fillBrush(tcol);
    if (fit.layout) {
      ctx->PushAxisAlignedClip(box, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
      float yOff = box.top + std::max(0.0f, ((box.bottom - box.top) - fit.height) * 0.5f);
      ctx->DrawTextLayout(D2D1::Point2F(box.left + 4.0f, yOff), fit.layout.Get(), tb.Get());
      ctx->PopAxisAlignedClip();
      if (!fit.fits) overflow.push_back(OverflowCard{box, wt});
    }
  }

  // Callout cards for translations that could not fit in-place.
  for (const auto& card : overflow) {
    float width = std::min(360.0f, std::max(120.0f, contentW - 16.0f));
    FittedText fit = fitText(gfx_->dwrite.Get(), gfx_->cardFmt.Get(), card.text, width - 16.0f, 300.0f, 13.5f, 10.0f);
    if (!fit.layout) continue;
    float height = fit.height + 12.0f;
    float x = std::clamp(card.box.left, ox + 8.0f, std::max(ox + 8.0f, W - border_ - 8.0f - width));
    float y = card.box.bottom + 4.0f;
    if (y + height > H - border_ - 4.0f) y = card.box.top - height - 4.0f;
    y = std::clamp(y, oy + 4.0f, std::max(oy + 4.0f, H - border_ - 4.0f - height));
    D2D1_RECT_F r = D2D1::RectF(x, y, x + width, y + height);
    auto bg = fillBrush(D2D1::ColorF(0.06f, 0.08f, 0.11f, 0.97f));
    D2D1_ROUNDED_RECT rr{r, 6.0f, 6.0f};
    ctx->FillRoundedRectangle(rr, bg.Get());
    auto border = fillBrush(D2D1::ColorF(0.30f, 0.76f, 1.0f, 0.7f));
    ctx->DrawRoundedRectangle(rr, border.Get(), 1.0f);
    auto tb = fillBrush(D2D1::ColorF(0.96f, 0.97f, 0.99f, 1.0f));
    ctx->DrawTextLayout(D2D1::Point2F(x + 8.0f, y + 6.0f), fit.layout.Get(), tb.Get());
  }

  ctx->EndDraw();
  gfx_->swapChain->Present(0, 0);
}

void OverlayWindow::setHoverFromPoint(int x, int y) {
  bool found = false;
  ButtonId id = ButtonId::Refresh;
  for (const auto& b : buttons_) {
    if (pointInRect(b.rect, x, y)) {
      found = true;
      id = b.id;
      break;
    }
  }
  if (found != hasHover_ || (found && id != hoverButton_)) {
    hasHover_ = found;
    hoverButton_ = id;
    render();
  }
}

void OverlayWindow::invokeButton(ButtonId id, bool backwards) {
  switch (id) {
    case ButtonId::Refresh:
      if (callbacks_.onRefresh) callbacks_.onRefresh();
      break;
    case ButtonId::Backend:
      if (callbacks_.onToggleBackend) callbacks_.onToggleBackend();
      break;
    case ButtonId::Source:
      if (backwards) {
        if (callbacks_.onCycleSourceBack) callbacks_.onCycleSourceBack();
      } else if (callbacks_.onCycleSource) {
        callbacks_.onCycleSource();
      }
      break;
    case ButtonId::Close:
      if (callbacks_.onQuit) callbacks_.onQuit();
      else PostMessageW(hwnd_, WM_CLOSE, 0, 0);
      break;
  }
}

LRESULT CALLBACK OverlayWindow::staticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  OverlayWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = reinterpret_cast<OverlayWindow*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    if (self) self->hwnd_ = hwnd;
  } else {
    self = reinterpret_cast<OverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  if (self) return self->wndProc(msg, wp, lp);
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT OverlayWindow::wndProc(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_NCCREATE:
      return TRUE;
    case WM_NCDESTROY: {
      SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
      LRESULT r = DefWindowProcW(hwnd_, msg, wp, lp);
      hwnd_ = nullptr;
      return r;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps{};
      BeginPaint(hwnd_, &ps);
      render();
      EndPaint(hwnd_, &ps);
      return 0;
    }
    case WM_SIZE: {
      int w = LOWORD(lp);
      int h = HIWORD(lp);
      if (wp != SIZE_MINIMIZED && w > 0 && h > 0) resizeGraphics(w, h);
      return 0;
    }
    case WM_GETMINMAXINFO: {
      auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
      mmi->ptMinTrackSize.x = 380;
      mmi->ptMinTrackSize.y = 220;
      return 0;
    }
    case WM_DPICHANGED: {
      auto* rc = reinterpret_cast<RECT*>(lp);
      if (rc) SetWindowPos(hwnd_, nullptr, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_NCHITTEST: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd_, &p);
      RECT rc{};
      GetClientRect(hwnd_, &rc);
      int W = rc.right - rc.left;
      int H = rc.bottom - rc.top;
      const int b = border_ + 2;
      bool left = p.x < b;
      bool right = p.x >= W - b;
      bool top = p.y < b;
      bool bottom = p.y >= H - b;
      if (top && left) return HTTOPLEFT;
      if (top && right) return HTTOPRIGHT;
      if (bottom && left) return HTBOTTOMLEFT;
      if (bottom && right) return HTBOTTOMRIGHT;
      if (left) return HTLEFT;
      if (right) return HTRIGHT;
      if (top) return HTTOP;
      if (bottom) return HTBOTTOM;
      computeButtons();
      for (const auto& btn : buttons_) {
        if (pointInRect(btn.rect, p.x, p.y)) return HTCLIENT;
      }
      if (p.y < titleH_) return HTCAPTION;
      return HTTRANSPARENT;
    }
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_SETCURSOR: {
      if (LOWORD(lp) == HTCLIENT) {
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(hwnd_, &p);
        bool overButton = false;
        for (const auto& btn : buttons_) overButton = overButton || pointInRect(btn.rect, p.x, p.y);
        SetCursor(LoadCursorW(nullptr, overButton ? IDC_HAND : IDC_ARROW));
        return TRUE;
      }
      break;
    }
    case WM_MOUSEMOVE: {
      int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
      if (!trackingMouse_) {
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hwnd_;
        TrackMouseEvent(&tme);
        trackingMouse_ = true;
      }
      setHoverFromPoint(x, y);
      return 0;
    }
    case WM_MOUSELEAVE:
      trackingMouse_ = false;
      if (hasHover_) {
        hasHover_ = false;
        render();
      }
      return 0;
    case WM_LBUTTONDOWN: {
      int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
      pressedRight_ = false;
      for (const auto& btn : buttons_) {
        if (pointInRect(btn.rect, x, y)) {
          pressed_ = true;
          pressedButton_ = btn.id;
          SetCapture(hwnd_);
          render();
          return 0;
        }
      }
      return 0;
    }
    case WM_RBUTTONDOWN: {
      int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
      for (const auto& btn : buttons_) {
        if (btn.id == ButtonId::Source && pointInRect(btn.rect, x, y)) {
          pressedRight_ = true;
          pressed_ = false;
          pressedButton_ = btn.id;
          SetCapture(hwnd_);
          render();
          return 0;
        }
      }
      return 0;
    }
    case WM_RBUTTONUP: {
      if (pressedRight_) {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        bool same = false;
        for (const auto& btn : buttons_) {
          if (btn.id == ButtonId::Source && pointInRect(btn.rect, x, y)) {
            same = true;
            break;
          }
        }
        pressedRight_ = false;
        ReleaseCapture();
        render();
        if (same) invokeButton(ButtonId::Source, true);
      }
      return 0;
    }
    case WM_LBUTTONUP: {
      if (pressed_) {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        bool same = false;
        for (const auto& btn : buttons_) {
          if (pointInRect(btn.rect, x, y)) {
            same = btn.id == pressedButton_;
            break;
          }
        }
        ButtonId id = pressedButton_;
        pressed_ = false;
        ReleaseCapture();
        render();
        if (same) invokeButton(id);
      }
      return 0;
    }
    case WM_CAPTURECHANGED:
      if (pressed_ || pressedRight_) {
        pressed_ = false;
        pressedRight_ = false;
        render();
      }
      return 0;
    case WM_ENTERSIZEMOVE:
      movingOrSizing_ = true;
      if (callbacks_.onInteraction) callbacks_.onInteraction(true);
      view_.items.clear();
      render();
      return 0;
    case WM_EXITSIZEMOVE:
      movingOrSizing_ = false;
      if (callbacks_.onInteraction) callbacks_.onInteraction(false);
      updateRegion();
      return 0;
    case WM_HOTKEY:
      if (wp == 1 && callbacks_.onRefresh) callbacks_.onRefresh();
      return 0;
    case WM_KEYDOWN:
      if (wp == VK_F5 && callbacks_.onRefresh) {
        callbacks_.onRefresh();
        return 0;
      }
      break;
    case WM_CLOSE:
      if (callbacks_.onQuit) {
        callbacks_.onQuit();
        return 0;
      }
      DestroyWindow(hwnd_);
      return 0;
    case WM_DESTROY:
      if (hotkeyRegistered_) {
        UnregisterHotKey(hwnd_, 1);
        hotkeyRegistered_ = false;
      }
      PostQuitMessage(0);
      return 0;
    default:
      if (msg >= WM_APP && callbacks_.onCustomMessage) {
        callbacks_.onCustomMessage(msg, wp, lp);
        return 0;
      }
      break;
  }
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

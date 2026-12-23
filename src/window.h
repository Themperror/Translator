#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "image.h"

struct OverlayItem {
  Rect box;  // capture-local coordinates (physical pixels)
  std::string original;
  std::string translation;
  std::string script;
  float confidence = 0.0f;
  uint8_t r = 0, g = 0, b = 0;  // sampled background color
};

struct FrameView {
  std::vector<OverlayItem> items;
  std::string status;
  std::string backendLabel = "Hy-MT2";
  std::string sourceLabel = "Auto";
  bool busy = false;
};

struct OverlayCallbacks {
  std::function<void()> onRefresh;
  std::function<void()> onToggleBackend;
  std::function<void()> onCycleSource;
  std::function<void()> onCycleSourceBack;
  std::function<void()> onQuit;
  std::function<void(bool)> onInteraction;
  std::function<void(const Rect&)> onRegionChanged;
  std::function<void(UINT, WPARAM, LPARAM)> onCustomMessage;
};

class OverlayWindow {
 public:
  OverlayWindow() = default;
  ~OverlayWindow();

  bool create(HINSTANCE instance, const OverlayCallbacks& callbacks, int x, int y, int w, int h);
  void show();
  void destroy();

  void setView(const FrameView& view);
  void clearItems();

  HWND hwnd() const { return hwnd_; }
  Rect contentClientRect() const;
  Rect contentScreenRect() const;
  int titleBarHeight() const { return titleH_; }
  int frameBorder() const { return border_; }

  static constexpr UINT kMsgPipeline = WM_APP + 1;

 private:
  enum class ButtonId { Refresh, Backend, Source, Close };
  struct Button {
    ButtonId id;
    Rect rect;
    std::wstring label;
  };

  static LRESULT CALLBACK staticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  static LRESULT CALLBACK lowLevelMouseProc(int code, WPARAM wp, LPARAM lp);
  LRESULT wndProc(UINT msg, WPARAM wp, LPARAM lp);

  void setClickThrough(bool clickThrough);
  bool isInteractiveScreenPoint(const POINT& screenPt);
  void onGlobalMouse(const POINT& screenPt, WPARAM msg);

  bool initGraphics();
  void shutdownGraphics();
  bool createSwapChain(int w, int h);
  void releaseTarget();
  bool createTarget();
  void resizeGraphics(int w, int h);
  void render();
  void computeButtons();
  void updateRegion();
  void setHoverFromPoint(int x, int y);
  void invokeButton(ButtonId id, bool backwards = false);

  HINSTANCE instance_ = nullptr;
  HWND hwnd_ = nullptr;
  OverlayCallbacks callbacks_;
  FrameView view_;
  std::vector<Button> buttons_;
  ButtonId hoverButton_ = ButtonId::Refresh;
  bool hasHover_ = false;
  bool pressed_ = false;
  bool pressedRight_ = false;
  ButtonId pressedButton_ = ButtonId::Refresh;
  bool trackingMouse_ = false;
  bool hotkeyRegistered_ = false;
  bool clickThrough_ = true;
  HHOOK mouseHook_ = nullptr;
  int clientW_ = 0, clientH_ = 0;
  int border_ = 6;
  int titleH_ = 36;
  bool movingOrSizing_ = false;

  // Direct3D 11 / Direct2D / DirectComposition
  struct Graphics;
  Graphics* gfx_ = nullptr;
};

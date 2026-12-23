#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>

#include "config.h"
#include "pipeline.h"
#include "util.h"
#include "window.h"

namespace {

std::string backendLabelFor(const std::string& backend) {
  return backend == "nllb" ? "NLLB" : "Hy-MT2";
}

std::string sourceLabelFor(const std::string& mode) {
  if (mode == "ja") return "JA";
  if (mode == "ko") return "KO";
  if (mode == "zh") return "ZH";
  if (mode == "fr") return "FR";
  if (mode == "de") return "DE";
  if (mode == "es") return "ES";
  if (mode == "asian") return "Asian";
  if (mode == "euro") return "Euro";
  return "Auto";
}

std::string nextSourceMode(const std::string& mode) {
  if (mode == "auto") return "asian";
  if (mode == "asian") return "euro";
  if (mode == "euro") return "ja";
  if (mode == "ja") return "ko";
  if (mode == "ko") return "zh";
  if (mode == "zh") return "fr";
  if (mode == "fr") return "de";
  if (mode == "de") return "es";
  return "auto";
}

std::string prevSourceMode(const std::string& mode) {
  if (mode == "auto") return "es";
  if (mode == "asian") return "auto";
  if (mode == "euro") return "asian";
  if (mode == "ja") return "euro";
  if (mode == "ko") return "ja";
  if (mode == "zh") return "ko";
  if (mode == "fr") return "zh";
  if (mode == "de") return "fr";
  if (mode == "es") return "de";
  return "auto";
}

struct App {
  Config cfg;
  std::string modelsDir;
  OverlayWindow window;
  Pipeline pipeline;
  bool quitting = false;

  FrameView makeView(const std::string& status, const std::vector<OverlayItem>& items = {}) {
    FrameView v;
    v.items = items;
    v.status = status;
    v.backendLabel = backendLabelFor(cfg.backend);
    v.sourceLabel = sourceLabelFor(cfg.sourceMode);
    return v;
  }

  void handlePipelineMessage() {
    PipelineResult res;
    while (pipeline.pollResult(res)) {
      FrameView v;
      v.items = std::move(res.items);
      v.status = res.status;
      v.backendLabel = res.backendLabel.empty() ? backendLabelFor(cfg.backend) : res.backendLabel;
      v.sourceLabel = res.sourceLabel.empty() ? sourceLabelFor(cfg.sourceMode) : res.sourceLabel;
      v.busy = res.busy;
      window.setView(v);
    }
  }
};

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR cmdLine, int) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool demo = cmdLine && wcsstr(cmdLine, L"--demo") != nullptr;

  auto* app = new App();
  app->cfg = loadConfig();
  app->modelsDir = app->cfg.modelsDir.empty() ? util::findModelsDir() : app->cfg.modelsDir;
  if (!demo) {
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::path(util::utf8ToWide(app->modelsDir)) / "ocr" / "det.onnx", ec)) {
      std::wstring msg = L"Models were not found.\n\nExpected: " + util::utf8ToWide(app->modelsDir) +
                         L"\\ocr\\det.onnx\n\nRun: python scripts\\fetch_models.py all\nor set TRANSLATOR_MODELS.";
      MessageBoxW(nullptr, msg.c_str(), L"Translator - models missing", MB_OK | MB_ICONERROR);
      delete app;
      return 1;
    }
  }

  // Window placement: restore saved position or center on the primary work area.
  RECT work{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  int winW = std::clamp(app->cfg.windowW, 380, std::max(380, (int)(work.right - work.left)));
  int winH = std::clamp(app->cfg.windowH, 220, std::max(220, (int)(work.bottom - work.top)));
  int winX = app->cfg.windowX;
  int winY = app->cfg.windowY;
  int vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
  int vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
  int vW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  int vH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  if (winX + winW <= vLeft + 40 || winY + winH <= vTop + 40 || winX >= vLeft + vW - 40 ||
      winY >= vTop + vH - 40) {
    winX = work.left + ((work.right - work.left) - winW) / 2;
    winY = work.top + ((work.bottom - work.top) - winH) / 2;
  }

  OverlayCallbacks callbacks;
  callbacks.onRefresh = [app]() { app->pipeline.requestRefresh(); };
  callbacks.onToggleBackend = [app]() {
    app->cfg.backend = app->cfg.backend == "llm" ? "nllb" : "llm";
    app->pipeline.setBackend(app->cfg.backend);
    app->window.setView(app->makeView("Switching model..."));
    saveConfig(app->cfg);
  };
  callbacks.onCycleSource = [app]() {
    app->cfg.sourceMode = nextSourceMode(app->cfg.sourceMode);
    app->pipeline.setSourceMode(app->cfg.sourceMode);
    app->window.setView(app->makeView("Source: " + sourceLabelFor(app->cfg.sourceMode)));
    saveConfig(app->cfg);
  };
  callbacks.onCycleSourceBack = [app]() {
    app->cfg.sourceMode = prevSourceMode(app->cfg.sourceMode);
    app->pipeline.setSourceMode(app->cfg.sourceMode);
    app->window.setView(app->makeView("Source: " + sourceLabelFor(app->cfg.sourceMode)));
    saveConfig(app->cfg);
  };
  callbacks.onQuit = [app]() {
    if (app->quitting) return;
    app->quitting = true;
    PostQuitMessage(0);
  };
  callbacks.onInteraction = [app](bool active) {
    if (active) {
      app->pipeline.setPaused(true);
    } else {
      app->pipeline.setPaused(false);
    }
  };
  callbacks.onRegionChanged = [app](const Rect& region) { app->pipeline.setRegion(region, true); };
  callbacks.onCustomMessage = [app](UINT msg, WPARAM, LPARAM) {
    if (msg == OverlayWindow::kMsgPipeline) app->handlePipelineMessage();
  };

  if (!app->window.create(instance, callbacks, winX, winY, winW, winH)) {
    MessageBoxW(nullptr, L"Failed to create the overlay window.", L"Translator", MB_OK | MB_ICONERROR);
    delete app;
    return 1;
  }
  if (demo) {
    FrameView v = app->makeView("Demo | Hy-MT2 | OCR 83ms | MT 420ms | 3 blocks");
    OverlayItem jp;
    jp.box = Rect{7, 9, 573, 45};
    jp.original = "こんにちは世界、これはテストです。";
    jp.translation = "Hello world, this is a test.";
    jp.r = 248;
    jp.g = 248;
    jp.b = 244;
    OverlayItem ko;
    ko.box = Rect{8, 84, 608, 51};
    ko.original = "안녕하세요 세계, 테스트입니다.";
    ko.translation = "Hello, world. This is a test.";
    ko.r = 248;
    ko.g = 248;
    ko.b = 244;
    OverlayItem zh;
    zh.box = Rect{5, 165, 490, 52};
    zh.original = "你好世界，这是一个测试。";
    zh.translation = "Hello world, this is a test.";
    zh.r = 248;
    zh.g = 248;
    zh.b = 244;
    v.items = {jp, ko, zh};
    app->window.setView(v);
  } else {
    app->window.setView(app->makeView("Starting..."));
  }
  app->window.show();

  HWND hwnd = app->window.hwnd();
  if (!demo) {
    PipelineOptions popts;
    popts.modelsDir = app->modelsDir;
    popts.backend = app->cfg.backend;
    popts.sourceMode = app->cfg.sourceMode;
    popts.gpuLayers = app->cfg.gpuLayers;
    popts.ctxSize = app->cfg.ctxSize;
    popts.pollIntervalMs = app->cfg.pollIntervalMs;
    popts.showTimings = app->cfg.showTimings;
    app->pipeline.start(popts, [hwnd]() { PostMessageW(hwnd, OverlayWindow::kMsgPipeline, 0, 0); });
    app->pipeline.setRegion(app->window.contentScreenRect(), true);
  }
  util::logLine(util::format("App started: models=%s backend=%s source=%s demo=%d", app->modelsDir.c_str(),
                             app->cfg.backend.c_str(), app->cfg.sourceMode.c_str(), demo ? 1 : 0));

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  app->pipeline.stop();
  RECT wr{};
  if (GetWindowRect(hwnd, &wr)) {
    app->cfg.windowX = wr.left;
    app->cfg.windowY = wr.top;
    app->cfg.windowW = wr.right - wr.left;
    app->cfg.windowH = wr.bottom - wr.top;
  }
  saveConfig(app->cfg);
  app->window.destroy();
  delete app;
  CoUninitialize();
  return 0;
}

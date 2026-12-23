#include <windows.h>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "gpu.h"
#include "image.h"
#include "lang.h"
#include "langid.h"
#include "ocr.h"
#include "translators.h"
#include "util.h"

static void usage() {
  std::printf(
      "Usage: translator_cli <image> [options]\n"
      "  --backend llm|nllb|both   translation backend(s) (default: both)\n"
      "  --models <dir>            models directory (default: auto-detect)\n"
      "  --source auto|asian|euro|ja|ko|zh|fr|de|es  source language mode (default: auto)\n"
      "  --cpu                     force llama.cpp to CPU (gpu-layers 0)\n"
      "  --gpu-layers <n>          llama.cpp GPU layers (-1 = all)\n"
      "  --no-translate            OCR only\n");
}

int wmain(int argc, wchar_t** argv) {
  SetConsoleOutputCP(CP_UTF8);
  setvbuf(stdout, nullptr, _IONBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);
  if (argc < 2) {
    usage();
    return 2;
  }
  std::string imagePath = util::wideToUtf8(argv[1]);
  std::string backend = "both";
  std::string modelsDir;
  std::string sourceMode = "auto";
  int gpuLayers = -1;
  bool translate = true;
  for (int i = 2; i < argc; ++i) {
    std::string arg = util::wideToUtf8(argv[i]);
    if (arg == "--backend" && i + 1 < argc) backend = util::lower(util::wideToUtf8(argv[++i]));
    else if (arg == "--models" && i + 1 < argc) modelsDir = util::wideToUtf8(argv[++i]);
    else if (arg == "--source" && i + 1 < argc) sourceMode = util::lower(util::wideToUtf8(argv[++i]));
    else if (arg == "--cpu") gpuLayers = 0;
    else if (arg == "--gpu-layers" && i + 1 < argc) gpuLayers = _wtoi(argv[++i]);
    else if (arg == "--no-translate") translate = false;
    else {
      std::printf("Unknown argument: %s\n", arg.c_str());
      usage();
      return 2;
    }
  }
  if (modelsDir.empty()) modelsDir = util::findModelsDir();
  std::printf("models: %s\n", modelsDir.c_str());
  const GpuInfo gpu = detectCudaGpu();
  const bool forceCpu = forceCpuRequested() || gpuLayers == 0;
  const bool useCuda = gpu.cudaUsable && !forceCpu;
  int llamaLayers = gpuLayers;
  if (llamaLayers < 0) llamaLayers = useCuda ? -1 : 0;
  if (forceCpu) llamaLayers = 0;
  if (gpu.deviceCount > 0) {
    std::printf("CUDA GPU: %s (%llu MB) -> %s\n", gpu.deviceName.c_str(), (unsigned long long)gpu.totalVramMB,
                useCuda ? "GPU" : "CPU");
  } else {
    std::printf("CUDA GPU: none detected -> CPU\n");
  }

  Image img;
  std::string err;
  if (!loadImageFile(util::utf8ToWide(imagePath), img, err)) {
    std::printf("image load failed: %s\n", err.c_str());
    return 1;
  }
  std::printf("image: %dx%d\n", img.width, img.height);

  PpOcr ocr;
  if (!ocr.load(modelsDir, err)) {
    std::printf("OCR load failed: %s\n", err.c_str());
    return 1;
  }
  auto t0 = util::nowMs();
  OcrResult res = ocr.recognize(img, sourceMode);
  auto t1 = util::nowMs();
  if (!res.error.empty()) {
    std::printf("OCR error: %s\n", res.error.c_str());
    return 1;
  }
  LangId langId;
  {
    std::string langErr;
    if (!langId.load(modelsDir, langErr)) std::printf("language ID: %s\n", langErr.c_str());
  }
  std::printf("OCR: %zu lines, det=%.1fms rec=%.1fms total=%lldms\n", res.lines.size(), res.detMs, res.recMs,
              (long long)(t1 - t0));
  for (size_t i = 0; i < res.lines.size(); ++i) {
    const auto& l = res.lines[i];
    std::string langCode = lang::scriptName(l.script);
    if (l.script == Script::English) {
      LangDetection det = langId.detectDetailed(l.text);
      langCode = det.code + (lang::looksLikeTechnicalText(l.text) ? " (technical)" : "");
    }
    std::printf("  [%zu] (%d,%d %dx%d) %s conf=%.2f  %s\n", i, l.box.x, l.box.y, l.box.w, l.box.h,
                langCode.c_str(), l.confidence, l.text.c_str());
  }
  if (!translate) return 0;

  const bool forcedCjk = sourceMode == "ja" || sourceMode == "ko" || sourceMode == "zh";
  const bool forcedLatin = lang::isLatinSourceMode(sourceMode);
  const bool modeAsian = sourceMode == "asian";
  const bool modeEuro = sourceMode == "euro";
  std::vector<std::string> texts;
  std::vector<std::string> langs;
  std::vector<size_t> lineIdx;
  for (size_t i = 0; i < res.lines.size(); ++i) {
    const auto& l = res.lines[i];
    if (!lang::hasVisibleText(l.text)) continue;
    std::string code;
    if (forcedCjk) {
      if (!lang::isCjk(l.script)) continue;
      code = sourceMode;
    } else if (modeAsian) {
      if (!lang::isCjk(l.script)) continue;
      code = lang::scriptName(l.script);
    } else if (forcedLatin) {
      if (l.script != Script::English) continue;
      code = sourceMode;
    } else if (modeEuro) {
      if (l.script != Script::English) continue;
      if (lang::looksLikeTechnicalText(l.text)) continue;
      LangDetection det = langId.detectDetailed(l.text);
      const float minConf = l.text.find(' ') == std::string::npos ? 0.80f : 0.65f;
      if (!lang::isEuroLang(det.code) || det.confidence < minConf) continue;
      code = det.code;
    } else if (lang::isCjk(l.script)) {
      code = lang::scriptName(l.script);
    } else if (l.script == Script::English) {
      if (lang::looksLikeTechnicalText(l.text)) continue;
      LangDetection det = langId.detectDetailed(l.text);
      const float minConf = l.text.find(' ') == std::string::npos ? 0.80f : 0.65f;
      if (!lang::isTranslatableLang(det.code) || det.confidence < minConf) continue;
      code = det.code;
    } else {
      continue;
    }
    texts.push_back(l.text);
    langs.push_back(code);
    lineIdx.push_back(i);
  }
  if (texts.empty()) {
    std::printf("No CJK lines to translate.\n");
    return 0;
  }

  auto runBackend = [&](std::unique_ptr<ITranslator> tr) {
    std::string loadErr;
    int64_t l0 = util::nowMs();
    if (!tr->load(modelsDir, loadErr)) {
      std::printf("\n[%s] load failed: %s\n", tr->name(), loadErr.c_str());
      return;
    }
    int64_t l1 = util::nowMs();
    auto translated = tr->translate(texts, langs);
    int64_t l2 = util::nowMs();
    std::printf("\n[%s] [%s] load=%lldms translate=%lldms\n", tr->name(), tr->device().c_str(),
                (long long)(l1 - l0), (long long)(l2 - l1));
    for (size_t k = 0; k < texts.size(); ++k) {
      std::printf("  %s\n    => %s\n", texts[k].c_str(), translated[k].c_str());
    }
  };

  if (backend == "llm" || backend == "both") {
    runBackend(createLlamaTranslator(llamaLayers, 2048));
  }
  if (backend == "nllb" || backend == "both") {
    runBackend(createNllbTranslator(4, useCuda));
  }
  return 0;
}

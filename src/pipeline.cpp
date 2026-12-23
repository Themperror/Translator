#include "pipeline.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "capture.h"
#include "gpu.h"
#include "lang.h"
#include "langid.h"
#include "ocr.h"
#include "translators.h"
#include "util.h"

namespace {

std::string backendLabel(const std::string& backend) {
  return backend == "nllb" ? "NLLB" : "Hy-MT2";
}

std::string sourceLabel(const std::string& mode) {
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

}  // namespace

struct Pipeline::Impl {
  PipelineOptions options;
  std::function<void()> notify;

  mutable std::mutex mutex;
  std::condition_variable cv;
  std::thread worker;
  bool running = false;
  bool stop = false;
  bool paused = false;
  bool wake = false;
  bool force = false;
  Rect region;
  uint64_t generation = 0;
  std::string backend = "llm";
  std::string sourceMode = "auto";
  bool showTimings = true;
  std::deque<PipelineResult> results;

  void publish(PipelineResult result, uint64_t gen, bool ignoreGeneration = false) {
    bool fire = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (stop) return;
      if (!ignoreGeneration && (gen != generation || paused)) return;
      results.push_back(std::move(result));
      while (results.size() > 8) results.pop_front();
      fire = true;
    }
    if (fire && notify) notify();
  }

  void workerLoop();
};

Pipeline::Pipeline() : impl_(std::make_unique<Impl>()) {}
Pipeline::~Pipeline() { stop(); }

bool Pipeline::start(const PipelineOptions& options, std::function<void()> notify) {
  stop();
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->options = options;
    impl_->notify = std::move(notify);
    impl_->backend = options.backend;
    impl_->sourceMode = options.sourceMode;
    impl_->showTimings = options.showTimings;
    impl_->stop = false;
    impl_->paused = false;
    impl_->wake = true;
    impl_->force = false;
    impl_->region = Rect{};
    impl_->generation++;
    impl_->results.clear();
    impl_->running = true;
  }
  impl_->worker = std::thread([this]() { impl_->workerLoop(); });
  return true;
}

void Pipeline::stop() {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->running) return;
    impl_->stop = true;
  }
  impl_->cv.notify_all();
  if (impl_->worker.joinable()) impl_->worker.join();
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->running = false;
}

void Pipeline::setRegion(const Rect& region, bool force) {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->region = region;
    impl_->generation++;
    impl_->force = impl_->force || force;
    impl_->wake = true;
  }
  impl_->cv.notify_all();
}

void Pipeline::requestRefresh() {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->force = true;
    impl_->wake = true;
  }
  impl_->cv.notify_all();
}

void Pipeline::setPaused(bool paused) {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->paused == paused) return;
    impl_->paused = paused;
    if (paused) impl_->generation++;
    impl_->wake = true;
  }
  impl_->cv.notify_all();
}

void Pipeline::setBackend(const std::string& backend) {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->backend == backend) return;
    impl_->backend = backend;
    impl_->generation++;
    impl_->wake = true;
  }
  impl_->cv.notify_all();
}

void Pipeline::setSourceMode(const std::string& sourceMode) {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->sourceMode == sourceMode) return;
    impl_->sourceMode = sourceMode;
    impl_->generation++;
    impl_->wake = true;
  }
  impl_->cv.notify_all();
}

void Pipeline::setShowTimings(bool show) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->showTimings = show;
}

bool Pipeline::pollResult(PipelineResult& out) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->results.empty()) return false;
  out = std::move(impl_->results.front());
  impl_->results.pop_front();
  return true;
}

void Pipeline::Impl::workerLoop() {
  util::logLine("Pipeline worker started");
  PpOcr ocr;
  std::string err;
  if (!ocr.load(options.modelsDir, err)) {
    util::logLine("Pipeline OCR load failed: " + err);
    PipelineResult r;
    {
      std::lock_guard<std::mutex> lock(mutex);
      r.generation = generation;
    }
    r.status = "OCR load failed: " + err;
    r.busy = false;
    publish(std::move(r), 0, true);
    // Stay alive so stop() can join cleanly.
    std::unique_lock<std::mutex> lock(mutex);
    cv.wait(lock, [&]() { return stop; });
    return;
  }

  LangId langId;
  {
    std::string langErr;
    if (!langId.load(options.modelsDir, langErr)) util::logLine("Language ID: " + langErr);
  }

  const GpuInfo gpu = detectCudaGpu();
  const bool forceCpu = forceCpuRequested() || options.gpuLayers == 0;
  const bool useCuda = gpu.cudaUsable && !forceCpu;
  int llamaLayers = options.gpuLayers;
  if (llamaLayers < 0) llamaLayers = useCuda ? -1 : 0;
  if (forceCpu) llamaLayers = 0;
  if (gpu.deviceCount > 0) {
    util::logLine(util::format("CUDA GPU detected: %s (%llu MB VRAM) -> %s", gpu.deviceName.c_str(),
                               (unsigned long long)gpu.totalVramMB,
                               useCuda ? "using GPU" : "using CPU"));
  } else {
    util::logLine("No NVIDIA CUDA GPU detected -> using CPU");
  }
  if (forceCpu && gpu.deviceCount > 0) util::logLine("CPU mode forced by configuration/environment");

  ScreenCapture capture;
  std::unique_ptr<ITranslator> translator;
  std::string loadedBackend;
  std::unordered_map<std::string, std::string> cache;
  uint64_t lastHash = 0;
  bool haveLastHash = false;
  uint64_t lastGeneration = 0;

  while (true) {
    Rect region{};
    uint64_t gen = 0;
    bool force = false;
    std::string backend;
    std::string sourceMode;
    int pollMs = 350;
    bool showTimings = true;
    {
      std::unique_lock<std::mutex> lock(mutex);
      while (!stop && (paused || this->region.empty())) cv.wait(lock);
      if (stop) break;
      if (!wake) {
        cv.wait_for(lock, std::chrono::milliseconds(std::max(100, options.pollIntervalMs)),
                    [&]() { return stop || paused || wake; });
        if (stop) break;
        if (paused || this->region.empty()) continue;
      }
      wake = false;
      region = this->region;
      gen = generation;
      force = this->force;
      this->force = false;
      backend = this->backend;
      sourceMode = this->sourceMode;
      pollMs = options.pollIntervalMs;
      showTimings = this->showTimings;
    }
    (void)pollMs;

    if (translator && loadedBackend != backend) {
      translator.reset();
      loadedBackend.clear();
      cache.clear();
      haveLastHash = false;
      util::logLine("Pipeline unloaded translator for backend switch");
    }

    auto isStale = [&]() {
      std::lock_guard<std::mutex> lock(mutex);
      return stop || paused || gen != generation || region != this->region;
    };

    int64_t t0 = util::nowMs();
    Image img;
    std::string capErr;
    if (!capture.capture(region.x, region.y, region.w, region.h, img, capErr)) {
      PipelineResult r;
      r.generation = gen;
      r.status = "Capture: " + capErr;
      r.backendLabel = backendLabel(backend);
      r.sourceLabel = sourceLabel(sourceMode);
      publish(std::move(r), gen);
      continue;
    }
    if (isStale()) continue;
    int64_t t1 = util::nowMs();

    OcrResult ocrResult = ocr.recognize(img, sourceMode);
    if (isStale()) continue;
    if (!ocrResult.error.empty()) {
      PipelineResult r;
      r.generation = gen;
      r.status = ocrResult.error;
      r.backendLabel = backendLabel(backend);
      r.sourceLabel = sourceLabel(sourceMode);
      publish(std::move(r), gen);
      continue;
    }
    int64_t t2 = util::nowMs();

    // Hash OCR text and boxes to detect changes.
    std::string key;
    key.reserve(1024);
    key += backend;
    key += '|';
    key += sourceMode;
    key += '|';
    for (const auto& line : ocrResult.lines) {
      key += line.text;
      key += '\x1f';
      key += std::to_string(line.box.x);
      key += ',';
      key += std::to_string(line.box.y);
      key += ',';
      key += std::to_string(line.box.w);
      key += ',';
      key += std::to_string(line.box.h);
      key += '\x1e';
    }
    uint64_t hash = (uint64_t)std::hash<std::string>{}(key);
    bool changed = force || !haveLastHash || hash != lastHash || gen != lastGeneration;
    if (!changed) {
      // Nothing to do; the next loop iteration will wait for the poll interval
      // or an explicit wake-up (move/refresh/backend change).
      continue;
    }
    lastHash = hash;
    haveLastHash = true;
    lastGeneration = gen;

    // Collect translatable lines.
    const bool forcedCjk = sourceMode == "ja" || sourceMode == "ko" || sourceMode == "zh";
    const bool forcedLatin = lang::isLatinSourceMode(sourceMode);
    const bool modeAsian = sourceMode == "asian";
    const bool modeEuro = sourceMode == "euro";
    std::vector<size_t> lineIdx;
    std::vector<std::string> texts;
    std::vector<std::string> langs;
    for (size_t i = 0; i < ocrResult.lines.size(); ++i) {
      const auto& line = ocrResult.lines[i];
      if (!lang::hasVisibleText(line.text)) continue;
      std::string code;
      if (forcedCjk) {
        if (!lang::isCjk(line.script)) continue;
        code = sourceMode;
      } else if (modeAsian) {
        if (!lang::isCjk(line.script)) continue;
        code = lang::scriptName(line.script);
      } else if (forcedLatin) {
        if (line.script != Script::English) continue;
        code = sourceMode;
      } else if (modeEuro) {
        if (line.script != Script::English) continue;
        if (lang::looksLikeTechnicalText(line.text)) continue;
        LangDetection det = langId.detectDetailed(line.text);
        const float minConf = line.text.find(' ') == std::string::npos ? 0.80f : 0.65f;
        if (!lang::isEuroLang(det.code) || det.confidence < minConf) continue;
        code = det.code;
      } else if (lang::isCjk(line.script)) {
        code = lang::scriptName(line.script);
      } else if (line.script == Script::English) {
        if (lang::looksLikeTechnicalText(line.text)) continue;
        LangDetection det = langId.detectDetailed(line.text);
        const float minConf = line.text.find(' ') == std::string::npos ? 0.80f : 0.65f;
        if (!lang::isTranslatableLang(det.code) || det.confidence < minConf) continue;
        code = det.code;
      } else {
        continue;
      }
      lineIdx.push_back(i);
      texts.push_back(line.text);
      langs.push_back(code);
    }

    auto makeResult = [&](std::vector<OverlayItem> items, std::string status, bool busy) {
      PipelineResult r;
      r.generation = gen;
      r.items = std::move(items);
      r.status = std::move(status);
      r.backendLabel = backendLabel(backend);
      r.sourceLabel = sourceLabel(sourceMode);
      r.busy = busy;
      return r;
    };

    if (texts.empty()) {
      util::logLine(util::format("Pipeline: %zu OCR lines, none translatable", ocrResult.lines.size()));
      std::string status = ocrResult.lines.empty() ? "No text detected" : "No translatable text";
      if (showTimings) {
        status += util::format(" | OCR %s | %s", util::formatMs((double)(t2 - t1)).c_str(),
                               backendLabel(backend).c_str());
      }
      publish(makeResult({}, status, false), gen);
      continue;
    }

    // Ensure backend is loaded.
    if (!translator) {
      PipelineResult busy = makeResult({}, "Loading " + backendLabel(backend) + " model...", true);
      publish(std::move(busy), gen);
      translator = backend == "nllb" ? createNllbTranslator(4, useCuda)
                                     : createLlamaTranslator(llamaLayers, options.ctxSize);
      std::string loadErr;
      int64_t l0 = util::nowMs();
      if (!translator->load(options.modelsDir, loadErr)) {
        util::logLine("Pipeline translator load failed: " + loadErr);
        translator.reset();
        haveLastHash = false;
        lastHash = 0;
        publish(makeResult({}, "Model load failed: " + loadErr, false), gen);
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait_for(lock, std::chrono::milliseconds(1500), [&]() { return stop; });
        continue;
      }
      loadedBackend = backend;
      cache.clear();
      util::logLine(util::format("Pipeline loaded %s [%s] in %s", translator->name(),
                                 translator->device().c_str(),
                                 util::formatMs((double)(util::nowMs() - l0)).c_str()));
      if (isStale()) continue;
    }

    // Translate with cache.
    int64_t t3 = util::nowMs();
    std::vector<std::string> translated(texts.size());
    std::vector<size_t> todoIdx;
    std::vector<std::string> todoTexts;
    std::vector<std::string> todoLangs;
    for (size_t i = 0; i < texts.size(); ++i) {
      std::string ck = backend + "|" + sourceMode + "|" + langs[i] + "|" + texts[i];
      auto it = cache.find(ck);
      if (it != cache.end()) {
        translated[i] = it->second;
      } else {
        todoIdx.push_back(i);
        todoTexts.push_back(texts[i]);
        todoLangs.push_back(langs[i]);
      }
    }
    if (!todoTexts.empty()) {
      std::vector<std::string> results;
      try {
        results = translator->translate(todoTexts, todoLangs);
      } catch (const std::exception& e) {
        util::logLine(std::string("Pipeline translate exception: ") + e.what());
      }
      for (size_t k = 0; k < todoIdx.size(); ++k) {
        std::string out = k < results.size() ? results[k] : std::string();
        size_t i = todoIdx[k];
        translated[i] = out;
        std::string ck = backend + "|" + sourceMode + "|" + langs[i] + "|" + texts[i];
        if (cache.size() >= 512) cache.erase(cache.begin());
        cache[ck] = out;
      }
    }
    int64_t t4 = util::nowMs();
    if (isStale()) continue;

    std::vector<OverlayItem> items;
    items.reserve(texts.size());
    int translatedCount = 0;
    for (size_t k = 0; k < lineIdx.size(); ++k) {
      if (translated[k].empty()) continue;
      const auto& line = ocrResult.lines[lineIdx[k]];
      OverlayItem item;
      item.box = line.box;
      item.original = line.text;
      item.translation = translated[k];
      item.script = langs[k];
      item.confidence = line.confidence;
      sampleAverageColor(img, line.box.x, line.box.y, line.box.w, line.box.h, item.r, item.g, item.b);
      items.push_back(std::move(item));
      ++translatedCount;
    }
    if (translatedCount == 0) {
      // Let the next poll retry (e.g. transient model error).
      haveLastHash = false;
    }
    util::logLine(util::format("Pipeline: %zu OCR lines, %zu translatable, %d translated", ocrResult.lines.size(),
                               texts.size(), translatedCount));
    std::string devTag = translator ? translator->device() : std::string();
    std::string backendTag = backendLabel(backend) + (devTag.empty() ? "" : " " + devTag);
    std::string status = util::format("%d blocks", translatedCount);
    if (showTimings) {
      status = util::format("%s | OCR %s | MT %s | %d blocks", backendTag.c_str(),
                            util::formatMs((double)(t2 - t0)).c_str(), util::formatMs((double)(t4 - t3)).c_str(),
                            translatedCount);
    }
    publish(makeResult(std::move(items), status, false), gen);
  }
}

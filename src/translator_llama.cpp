#include "translators.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "llama.h"
#include "util.h"

namespace {

const char* kBos = "<\xEF\xBD\x9Chy_begin\xE2\x96\x81of\xE2\x96\x81sentence\xEF\xBD\x9C>";
const char* kUser = "<\xEF\xBD\x9Chy_User\xEF\xBD\x9C>";
const char* kAssistant = "<\xEF\xBD\x9Chy_Assistant\xEF\xBD\x9C>";

void llamaLogCallback(enum ggml_log_level level, const char* text, void* /*user*/) {
  if (level == GGML_LOG_LEVEL_ERROR) {
    util::logLine(std::string("llama: ") + util::trim(text ? text : ""));
  }
}

void ensureBackend() {
  static std::once_flag once;
  std::call_once(once, []() {
    llama_log_set(llamaLogCallback, nullptr);
    llama_backend_init();
  });
}

}  // namespace

class LlamaTranslator final : public ITranslator {
 public:
  LlamaTranslator(int gpuLayers, int ctxSize) : gpuLayers_(gpuLayers), ctxSize_(ctxSize) {}
  ~LlamaTranslator() override { unload(); }

  const char* name() const override { return "Hy-MT2-1.8B (llama.cpp)"; }
  std::string device() const override { return onGpu_ ? "GPU" : "CPU"; }

  bool load(const std::string& modelsDir, std::string& err) override {
    unload();
    try {
      ensureBackend();
      std::filesystem::path modelPath =
          std::filesystem::path(util::utf8ToWide(modelsDir)) / "hymt2" / "Hy-MT2-1.8B-Q4_K_M.gguf";
      std::error_code ec;
      if (!std::filesystem::exists(modelPath, ec)) {
        err = "Hy-MT2 GGUF not found at " + util::wideToUtf8(modelPath.wstring()) +
              " (run scripts/fetch_models.py hymt2)";
        return false;
      }
      const std::string pathUtf8 = util::wideToUtf8(modelPath.wstring());
      auto attempt = [&](int layers, int& threadsOut) -> bool {
        llama_model_params mp = llama_model_default_params();
        mp.n_gpu_layers = layers;
        llama_model* model = llama_model_load_from_file(pathUtf8.c_str(), mp);
        if (!model) {
          err = "llama_model_load_from_file failed for " + pathUtf8;
          return false;
        }
        llama_context_params cp = llama_context_default_params();
        cp.n_ctx = (uint32_t)ctxSize_;
        cp.n_batch = std::min<uint32_t>(512, (uint32_t)ctxSize_);
        cp.n_ubatch = std::min<uint32_t>(512, (uint32_t)ctxSize_);
        unsigned hc = std::thread::hardware_concurrency();
        int threads = (int)std::clamp(hc == 0 ? 4u : hc, 2u, 8u);
        cp.n_threads = threads;
        cp.n_threads_batch = threads;
        llama_context* ctx = llama_init_from_model(model, cp);
        if (!ctx) {
          llama_model_free(model);
          err = "llama_init_from_model failed";
          return false;
        }
        model_ = model;
        ctx_ = ctx;
        vocab_ = llama_model_get_vocab(model_);
        threadsOut = threads;
        onGpu_ = layers != 0 && ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU) != nullptr;
        return true;
      };
      int threads = 0;
      int requestedLayers = gpuLayers_;
      if (!attempt(requestedLayers, threads)) {
        if (requestedLayers != 0) {
          util::logLine(std::string("Hy-MT2 GPU load failed, retrying on CPU: ") + err);
          unload();
          err.clear();
          if (!attempt(0, threads)) return false;
          requestedLayers = 0;
        } else {
          return false;
        }
      }
      util::logLine(util::format("Hy-MT2 loaded (device=%s, gpu_layers=%d, ctx=%d, threads=%d, n_vocab=%d)",
                                 onGpu_ ? "GPU" : "CPU", requestedLayers, ctxSize_, threads,
                                 llama_vocab_n_tokens(vocab_)));
      return true;
    } catch (const std::exception& e) {
      err = std::string("Hy-MT2 load failed: ") + e.what();
      return false;
    }
  }

  std::vector<std::string> translate(const std::vector<std::string>& texts,
                                     const std::vector<std::string>& sourceLangs) override {
    (void)sourceLangs;
    std::vector<std::string> out(texts.size());
    if (!model_ || !ctx_ || !vocab_) return out;
    for (size_t i = 0; i < texts.size(); ++i) {
      out[i] = translateOne(texts[i]);
    }
    return out;
  }

 private:
  std::string translateOne(const std::string& text) {
    const std::string content =
        "Translate the following text into English. Note that you should **only output the translated "
        "result without any additional explanation**:\n\n" +
        text;
    const std::string prompt = std::string(kBos) + kUser + content + kAssistant;

    const int32_t needed = -llama_tokenize(vocab_, prompt.data(), (int32_t)prompt.size(), nullptr, 0, false, true);
    if (needed <= 0 || needed >= ctxSize_ - 64) {
      util::logLine(util::format("Hy-MT2: prompt tokenization failed (needed=%d)", needed));
      return {};
    }
    std::vector<llama_token> tokens((size_t)needed);
    if (llama_tokenize(vocab_, prompt.data(), (int32_t)prompt.size(), tokens.data(), (int32_t)tokens.size(), false,
                       true) < 0) {
      util::logLine("Hy-MT2: tokenization failed");
      return {};
    }
    if (tokens.size() >= (size_t)ctxSize_ - 64) return {};

    llama_memory_clear(llama_get_memory(ctx_), true);
    llama_batch batch = llama_batch_get_one(tokens.data(), (int32_t)tokens.size());
    if (llama_decode(ctx_, batch) != 0) {
      util::logLine("Hy-MT2: prompt decode failed");
      return {};
    }

    llama_sampler* smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler_chain_add(smpl, llama_sampler_init_greedy());
    const int maxNew = std::clamp((int)text.size() * 3 + 48, 64, 512);
    std::string result;
    for (int step = 0; step < maxNew; ++step) {
      llama_token id = llama_sampler_sample(smpl, ctx_, -1);
      if (llama_vocab_is_eog(vocab_, id)) break;
      llama_sampler_accept(smpl, id);
      if (!llama_vocab_is_control(vocab_, id)) {
        char buf[256];
        int n = llama_token_to_piece(vocab_, id, buf, (int32_t)sizeof(buf), 0, false);
        if (n < 0) {
          std::vector<char> big((size_t)(-n));
          n = llama_token_to_piece(vocab_, id, big.data(), (int32_t)big.size(), 0, false);
          if (n > 0) result.append(big.data(), (size_t)n);
        } else if (n > 0) {
          result.append(buf, (size_t)n);
        }
      }
      llama_batch next = llama_batch_get_one(&id, 1);
      if (llama_decode(ctx_, next) != 0) break;
    }
    llama_sampler_free(smpl);
    return util::trim(result);
  }

  void unload() {
    if (ctx_) {
      llama_free(ctx_);
      ctx_ = nullptr;
    }
    if (model_) {
      llama_model_free(model_);
      model_ = nullptr;
    }
    vocab_ = nullptr;
  }

  int gpuLayers_ = -1;
  int ctxSize_ = 2048;
  bool onGpu_ = false;
  llama_model* model_ = nullptr;
  llama_context* ctx_ = nullptr;
  const llama_vocab* vocab_ = nullptr;
};

std::unique_ptr<ITranslator> createLlamaTranslator(int gpuLayers, int ctxSize) {
  return std::make_unique<LlamaTranslator>(gpuLayers, ctxSize);
}

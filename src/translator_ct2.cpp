#include "translators.h"

#include <ctranslate2/translator.h>
#include <ctranslate2/translation.h>
#include <sentencepiece_processor.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "lang.h"
#include "util.h"

class NllbTranslator final : public ITranslator {
 public:
  NllbTranslator(int threads = 4, bool useCuda = false) : threads_(threads), useCuda_(useCuda) {}

  const char* name() const override { return "NLLB-200 600M (CTranslate2)"; }
  std::string device() const override { return onGpu_ ? "GPU" : "CPU"; }

  bool load(const std::string& modelsDir, std::string& err) override {
    try {
      std::filesystem::path dir = std::filesystem::path(util::utf8ToWide(modelsDir)) / "nllb";
      std::filesystem::path modelDir = dir / "model";
      std::filesystem::path spmPath = dir / "flores200_sacrebleu_tokenizer_spm.model";
      std::error_code ec;
      if (!std::filesystem::exists(modelDir / "model.bin", ec) || !std::filesystem::exists(spmPath, ec)) {
        err = "NLLB model not found under " + util::wideToUtf8(dir.wstring()) +
              " (run scripts/fetch_models.py nllb)";
        return false;
      }
      auto st = sp_.Load(util::wideToUtf8(spmPath.wstring()));
      if (!st.ok()) {
        err = "SentencePiece load failed: " + std::string(st.ToString());
        return false;
      }
      ctranslate2::ReplicaPoolConfig cfg;
      cfg.num_threads_per_replica = threads_;
      const std::string modelPath = util::wideToUtf8(modelDir.wstring());
      if (useCuda_) {
        try {
          translator_ = std::make_unique<ctranslate2::Translator>(
              modelPath, ctranslate2::Device::CUDA, ctranslate2::ComputeType::AUTO,
              std::vector<int>{0}, false, cfg);
          onGpu_ = true;
          util::logLine("NLLB loaded on CUDA GPU from " + modelPath);
          return true;
        } catch (const std::exception& e) {
          util::logLine(std::string("NLLB CUDA load failed, falling back to CPU: ") + e.what());
          translator_.reset();
          onGpu_ = false;
        }
      }
      translator_ = std::make_unique<ctranslate2::Translator>(
          modelPath, ctranslate2::Device::CPU, ctranslate2::ComputeType::DEFAULT,
          std::vector<int>{0}, false, cfg);
      onGpu_ = false;
      util::logLine("NLLB loaded on CPU from " + modelPath);
      return true;
    } catch (const std::exception& e) {
      err = std::string("NLLB load failed: ") + e.what();
      return false;
    }
  }

  std::vector<std::string> translate(const std::vector<std::string>& texts,
                                     const std::vector<std::string>& sourceLangs) override {
    std::vector<std::string> out(texts.size());
    if (!translator_ || texts.empty()) return out;
    std::vector<std::vector<std::string>> sources;
    std::vector<std::vector<std::string>> prefixes;
    std::vector<size_t> indices;
    sources.reserve(texts.size());
    prefixes.reserve(texts.size());
    indices.reserve(texts.size());
    for (size_t i = 0; i < texts.size(); ++i) {
      std::string code = "ja";
      if (i < sourceLangs.size() && !sourceLangs[i].empty()) code = sourceLangs[i];
      const char* nllbSrc = lang::nllbCodeForLang(code);
      if (!nllbSrc) {
        out[i] = texts[i];
        continue;
      }
      std::vector<std::string> pieces = sp_.EncodeAsPieces(texts[i]);
      if (pieces.empty()) {
        out[i] = texts[i];
        continue;
      }
      std::vector<std::string> tokens;
      tokens.reserve(pieces.size() + 2);
      tokens.emplace_back(nllbSrc);
      for (auto& p : pieces) tokens.push_back(std::move(p));
      tokens.emplace_back("</s>");
      sources.push_back(std::move(tokens));
      prefixes.push_back({"eng_Latn"});
      indices.push_back(i);
    }
    if (sources.empty()) return out;
    try {
      ctranslate2::TranslationOptions opts;
      opts.beam_size = 2;
      opts.max_decoding_length = 256;
      opts.max_input_length = 512;
      opts.num_hypotheses = 1;
      auto results = translator_->translate_batch(sources, prefixes, opts);
      for (size_t k = 0; k < results.size() && k < indices.size(); ++k) {
        size_t i = indices[k];
        auto& hyp = results[k].hypotheses[0];
        std::vector<std::string> pieces;
        pieces.reserve(hyp.size());
        for (const auto& tok : hyp) {
          if (tok == "eng_Latn") continue;
          pieces.push_back(tok);
        }
        std::string decoded = sp_.DecodePieces(pieces);
        decoded = util::trim(decoded);
        out[i] = decoded;
      }
    } catch (const std::exception& e) {
      util::logLine(std::string("NLLB translate error: ") + e.what());
    }
    return out;
  }

 private:
  int threads_ = 4;
  bool useCuda_ = false;
  bool onGpu_ = false;
  sentencepiece::SentencePieceProcessor sp_;
  std::unique_ptr<ctranslate2::Translator> translator_;
};

std::unique_ptr<ITranslator> createNllbTranslator(int threads, bool useCuda) {
  return std::make_unique<NllbTranslator>(threads, useCuda);
}

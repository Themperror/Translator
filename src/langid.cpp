#include "langid.h"

#include <fasttext.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "lang.h"
#include "util.h"

namespace {

LangDetection detectHeuristic(const std::string& text) {
  int fr = 0, de = 0, es = 0, it = 0, pt = 0, nl = 0, en = 0;
  std::string ascii;
  size_t i = 0;
  uint32_t cp = 0;
  while (lang::decodeUtf8(text, i, cp)) {
    if (cp < 128) {
      ascii.push_back((char)std::tolower((unsigned char)cp));
    } else {
      ascii.push_back(' ');
      if (cp == 0x00F1 || cp == 0x00BF || cp == 0x00A1) es += 4;
      else if (cp == 0x00DF || cp == 0x00E4 || cp == 0x00F6 || cp == 0x00FC) de += 3;
      else if (cp == 0x00E3 || cp == 0x00F5) pt += 4;
      else if (cp == 0x00E9 || cp == 0x00E8 || cp == 0x00EA || cp == 0x00E0 || cp == 0x00E7 ||
               cp == 0x00F9 || cp == 0x0153 || cp == 0x00EE || cp == 0x00EF || cp == 0x00FB) fr += 3;
      else if (cp == 0x00EC || cp == 0x00F2) it += 2;
    }
  }
  auto words = [&](std::initializer_list<const char*> list) {
    std::unordered_set<std::string> s;
    for (const char* w : list) s.insert(w);
    return s;
  };
  static const auto kFr = words({"le", "la", "les", "est", "et", "une", "des", "pour", "dans", "que", "qui", "ce", "pas", "avec", "bonjour"});
  static const auto kDe = words({"der", "die", "das", "und", "ist", "nicht", "ein", "eine", "mit", "ich", "zu", "den", "dem", "auch", "hallo"});
  static const auto kEs = words({"el", "la", "los", "las", "es", "que", "por", "para", "una", "un", "con", "esta", "este", "no", "hola"});
  static const auto kIt = words({"il", "lo", "la", "gli", "che", "per", "una", "un", "di", "non", "ciao", "sono"});
  static const auto kPt = words({"os", "as", "que", "para", "uma", "um", "nao", "com", "ola", "voce"});
  static const auto kNl = words({"het", "een", "en", "van", "is", "niet", "dat", "op", "te", "hallo"});
  static const auto kEn = words({"the", "is", "this", "that", "and", "to", "of", "in", "it", "you", "hello", "world", "with", "for"});
  std::istringstream iss(ascii);
  std::string word;
  while (iss >> word) {
    if (kFr.count(word)) ++fr;
    if (kDe.count(word)) ++de;
    if (kEs.count(word)) ++es;
    if (kIt.count(word)) ++it;
    if (kPt.count(word)) ++pt;
    if (kNl.count(word)) ++nl;
    if (kEn.count(word)) ++en;
  }
  int best = std::max({fr, de, es, it, pt, nl, en});
  if (best == 0) return {"en", 0.5f};
  if (en == best) return {"en", 0.6f};
  if (fr == best) return {"fr", 0.8f};
  if (de == best) return {"de", 0.8f};
  if (es == best) return {"es", 0.8f};
  if (it == best) return {"it", 0.8f};
  if (pt == best) return {"pt", 0.8f};
  return {"nl", 0.8f};
}

}  // namespace

struct LangId::Impl {
  std::unique_ptr<fasttext::FastText> model;
  bool loaded = false;
};

LangId::LangId() : impl_(std::make_unique<Impl>()) {}
LangId::~LangId() = default;

bool LangId::modelLoaded() const { return impl_ && impl_->loaded; }

bool LangId::load(const std::string& modelsDir, std::string& err) {
  try {
    std::filesystem::path path =
        std::filesystem::path(util::utf8ToWide(modelsDir)) / "langid" / "lid.176.ftz";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
      err = "language ID model not found at " + util::wideToUtf8(path.wstring()) +
            " (run scripts/fetch_models.py langid); using heuristic fallback";
      return false;
    }
    auto model = std::make_unique<fasttext::FastText>();
    model->loadModel(util::wideToUtf8(path.wstring()));
    impl_->model = std::move(model);
    impl_->loaded = true;
    util::logLine("Language ID model loaded (fastText lid.176.ftz)");
    return true;
  } catch (const std::exception& e) {
    err = std::string("language ID model load failed: ") + e.what();
    return false;
  }
}

std::string LangId::detect(const std::string& text) const { return detectDetailed(text).code; }

LangDetection LangId::detectDetailed(const std::string& text) const {
  if (!impl_ || text.empty()) return {"unknown", 0.0f};
  if (impl_->loaded && impl_->model) {
    try {
      std::istringstream in(text);
      std::vector<std::pair<fasttext::real, std::string>> predictions;
      impl_->model->predictLine(in, predictions, 1, 0.0f);
      if (!predictions.empty()) {
        std::string label = predictions[0].second;
        const std::string prefix = "__label__";
        if (label.compare(0, prefix.size(), prefix) == 0) label = label.substr(prefix.size());
        if (label == "nb") label = "no";
        if (label == "yue") label = "zh";
        return {label, (float)predictions[0].first};
      }
    } catch (...) {
    }
  }
  return detectHeuristic(text);
}

#pragma once

#include <cstdint>
#include <string>

enum class Script { Unknown, English, Japanese, Korean, Chinese };

namespace lang {

inline bool decodeUtf8(const std::string& s, size_t& i, uint32_t& cp) {
  if (i >= s.size()) return false;
  unsigned char c = (unsigned char)s[i];
  if (c < 0x80) {
    cp = c;
    i += 1;
    return true;
  }
  int extra = 0;
  if ((c & 0xE0) == 0xC0) {
    cp = c & 0x1F;
    extra = 1;
  } else if ((c & 0xF0) == 0xE0) {
    cp = c & 0x0F;
    extra = 2;
  } else if ((c & 0xF8) == 0xF0) {
    cp = c & 0x07;
    extra = 3;
  } else {
    cp = 0xFFFD;
    i += 1;
    return true;
  }
  if (i + (size_t)extra >= s.size() + 1) {
    // fall through with bounds checks below
  }
  for (int k = 0; k < extra; ++k) {
    if (i + 1 + (size_t)k >= s.size()) {
      cp = 0xFFFD;
      i = s.size();
      return true;
    }
    unsigned char cc = (unsigned char)s[i + 1 + (size_t)k];
    if ((cc & 0xC0) != 0x80) {
      cp = 0xFFFD;
      i += 1;
      return true;
    }
    cp = (cp << 6) | (cc & 0x3F);
  }
  i += 1 + (size_t)extra;
  return true;
}

inline bool isKana(uint32_t cp) {
  return (cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0x31F0 && cp <= 0x31FF) ||
         (cp >= 0xFF66 && cp <= 0xFF9D);
}
inline bool isHangul(uint32_t cp) {
  return (cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0x1100 && cp <= 0x11FF) ||
         (cp >= 0x3130 && cp <= 0x318F) || (cp >= 0xA960 && cp <= 0xA97F) ||
         (cp >= 0xD7B0 && cp <= 0xD7FF);
}
inline bool isHan(uint32_t cp) {
  return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
         (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0x20000 && cp <= 0x2FA1F) ||
         (cp >= 0x2E80 && cp <= 0x2EFF);
}
inline bool isLatin(uint32_t cp) {
  return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
         (cp >= 0x00C0 && cp <= 0x024F) || (cp >= 0x1E00 && cp <= 0x1EFF);
}
inline bool isPunctOrSpace(uint32_t cp) {
  return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x3000 ||
         (cp >= 0x3000 && cp <= 0x303F) || (cp >= 0xFF00 && cp <= 0xFF0F) ||
         (cp >= 0x2000 && cp <= 0x206F);
}

inline Script detectScript(const std::string& text) {
  int kana = 0, hangul = 0, han = 0, latin = 0, other = 0;
  size_t i = 0;
  uint32_t cp = 0;
  while (decodeUtf8(text, i, cp)) {
    if (isKana(cp)) ++kana;
    else if (isHangul(cp)) ++hangul;
    else if (isHan(cp)) ++han;
    else if (isLatin(cp)) ++latin;
    else if (isPunctOrSpace(cp) || (cp >= '0' && cp <= '9')) {
    } else if (cp != 0xFFFD) ++other;
  }
  if (kana > 0) return Script::Japanese;
  if (hangul > 0) return Script::Korean;
  if (han > 0) return Script::Chinese;
  if (latin > 0) return Script::English;
  return Script::Unknown;
}

inline bool isCjk(Script s) {
  return s == Script::Japanese || s == Script::Korean || s == Script::Chinese;
}

inline const char* scriptName(Script s) {
  switch (s) {
    case Script::Japanese: return "ja";
    case Script::Korean: return "ko";
    case Script::Chinese: return "zh";
    case Script::English: return "en";
    default: return "??";
  }
}

inline const char* nllbCode(Script s) {
  switch (s) {
    case Script::Japanese: return "jpn_Jpan";
    case Script::Korean: return "kor_Hang";
    case Script::Chinese: return "zho_Hans";
    case Script::English: return "eng_Latn";
    default: return "eng_Latn";
  }
}

inline Script scriptFromCode(const std::string& code) {
  if (code == "ja" || code == "jp" || code == "jpn") return Script::Japanese;
  if (code == "ko" || code == "kr" || code == "kor") return Script::Korean;
  if (code == "zh" || code == "cn" || code == "zho") return Script::Chinese;
  if (code == "en" || code == "eng") return Script::English;
  return Script::Unknown;
}

inline const char* nllbCodeForLang(const std::string& code) {
  struct Entry {
    const char* code;
    const char* nllb;
  };
  static const Entry kMap[] = {
      {"en", "eng_Latn"}, {"ja", "jpn_Jpan"}, {"ko", "kor_Hang"}, {"zh", "zho_Hans"},
      {"fr", "fra_Latn"}, {"de", "deu_Latn"}, {"es", "spa_Latn"}, {"it", "ita_Latn"},
      {"pt", "por_Latn"}, {"nl", "nld_Latn"}, {"pl", "pol_Latn"}, {"tr", "tur_Latn"},
      {"ca", "cat_Latn"}, {"gl", "glg_Latn"}, {"eu", "eus_Latn"},
      {"vi", "vie_Latn"}, {"id", "ind_Latn"}, {"ms", "zsm_Latn"}, {"tl", "tgl_Latn"},
      {"cs", "ces_Latn"}, {"sv", "swe_Latn"}, {"da", "dan_Latn"}, {"no", "nob_Latn"},
      {"nb", "nob_Latn"}, {"fi", "fin_Latn"}, {"hu", "hun_Latn"}, {"ro", "ron_Latn"},
      {"sk", "slk_Latn"}, {"hr", "hrv_Latn"}, {"sl", "slv_Latn"}, {"et", "est_Latn"},
      {"lv", "lvs_Latn"}, {"lt", "lit_Latn"}, {"ru", "rus_Cyrl"}, {"uk", "ukr_Cyrl"},
      {"ar", "arb_Arab"}, {"hi", "hin_Deva"}, {"th", "tha_Thai"}, {"he", "heb_Hebr"},
      {"el", "ell_Grek"},
  };
  for (const auto& e : kMap) {
    if (code == e.code) return e.nllb;
  }
  return nullptr;
}

inline bool isAsianLang(const std::string& code) {
  return code == "ja" || code == "ko" || code == "zh";
}

inline bool isEuroLang(const std::string& code) {
  static const char* kLangs[] = {
      "fr", "de", "es", "it", "pt", "nl", "pl", "cs", "sv", "da", "no", "nb", "fi",
      "hu", "ro", "sk", "hr", "sl", "et", "lv", "lt", "tr", "ca", "gl", "eu"};
  for (const char* c : kLangs) {
    if (code == c) return true;
  }
  return false;
}

inline bool isTranslatableLang(const std::string& code) {
  return !code.empty() && code != "en" && code != "unknown" && nllbCodeForLang(code) != nullptr;
}

inline bool isLatinSourceMode(const std::string& mode) {
  return mode == "fr" || mode == "de" || mode == "es";
}

// Heuristic guard against translating DLL names, paths, identifiers, versions,
// etc. that the language detector may otherwise guess as a foreign language.
inline bool looksLikeTechnicalText(const std::string& text) {
  if (text.empty()) return true;
  int letters = 0, digits = 0, spaces = 0, dots = 0, underscores = 0, separators = 0;
  int asciiLetters = 0, asciiUpper = 0;
  size_t i = 0;
  uint32_t cp = 0;
  while (decodeUtf8(text, i, cp)) {
    if (cp == ' ') {
      ++spaces;
    } else if (cp == '.') {
      ++dots;
    } else if (cp == '_') {
      ++underscores;
    } else if (cp == '\\' || cp == '/' || cp == ':' || cp == '|' || cp == '<' || cp == '>' || cp == '"' ||
               cp == '*' || cp == '?') {
      ++separators;
    } else if (cp >= '0' && cp <= '9') {
      ++digits;
    } else if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
      ++letters;
      ++asciiLetters;
      if (cp >= 'A' && cp <= 'Z') ++asciiUpper;
    } else if (isLatin(cp) || isHan(cp) || isHangul(cp) || isKana(cp)) {
      ++letters;
    }
  }
  if (letters < 2) return true;
  if (separators > 0) return true;
  if (digits > letters) return true;
  if (spaces == 0) {
    // File name with an extension (e.g. msvcp140.dll, foo.json).
    size_t dot = text.rfind('.');
    if (dot != std::string::npos && dot > 0 && dot + 2 <= text.size() && text.size() - dot - 1 <= 5) {
      bool extAlnum = true;
      for (size_t k = dot + 1; k < text.size(); ++k) {
        if (!((text[k] >= 'a' && text[k] <= 'z') || (text[k] >= 'A' && text[k] <= 'Z') ||
              (text[k] >= '0' && text[k] <= '9'))) {
          extAlnum = false;
          break;
        }
      }
      if (extAlnum) return true;
    }
    if (dots > 0) return true;  // versions / dotted identifiers
    if (digits > 0 || underscores > 0) return true;  // identifiers, DLL names without extension
    if (asciiLetters >= 5 && asciiUpper == asciiLetters) return true;  // ALLCAPS token
    if (text.size() > 32) return true;  // long single token
  }
  return false;
}

inline bool hasVisibleText(const std::string& text) {
  size_t i = 0;
  uint32_t cp = 0;
  while (decodeUtf8(text, i, cp)) {
    if (isKana(cp) || isHangul(cp) || isHan(cp) || isLatin(cp)) return true;
  }
  return false;
}

}  // namespace lang

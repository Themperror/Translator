#include "util.h"

#include <windows.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <vector>

namespace util {

std::string wideToUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  auto isSpace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (a < b && isSpace((unsigned char)s[a])) ++a;
  while (b > a && isSpace((unsigned char)s[b - 1])) --b;
  return s.substr(a, b - a);
}

std::string lower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  }
  return s;
}

std::string formatMs(double ms) {
  char buf[64];
  if (ms >= 1000.0) {
    std::snprintf(buf, sizeof(buf), "%.2fs", ms / 1000.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%.0fms", ms);
  }
  return buf;
}

std::string format(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  va_list copy;
  va_copy(copy, args);
  int n = std::vsnprintf(nullptr, 0, fmt, copy);
  va_end(copy);
  if (n < 0) {
    va_end(args);
    return {};
  }
  std::string out((size_t)n + 1, '\0');
  std::vsnprintf(out.data(), (size_t)n + 1, fmt, args);
  va_end(args);
  out.resize((size_t)n);
  return out;
}

void logLine(const std::string& msg) {
  static std::mutex m;
  std::lock_guard<std::mutex> lock(m);
  SYSTEMTIME st;
  GetLocalTime(&st);
  char prefix[64];
  std::snprintf(prefix, sizeof(prefix), "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
  std::string line = prefix + msg + "\n";
  OutputDebugStringA(line.c_str());
  FILE* f = nullptr;
  if (fopen_s(&f, "translator.log", "ab") == 0 && f) {
    fwrite(line.data(), 1, line.size(), f);
    fclose(f);
  }
}

std::wstring exeDir() {
  wchar_t buf[MAX_PATH * 4];
  DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
  if (n == 0) return L".";
  std::filesystem::path p(std::wstring(buf, n));
  return p.parent_path().wstring();
}

std::string findModelsDir() {
  namespace fs = std::filesystem;
  std::vector<fs::path> candidates;
  if (const char* env = std::getenv("TRANSLATOR_MODELS")) {
    candidates.emplace_back(utf8ToWide(env));
  }
  std::error_code ec;
  fs::path cwd = fs::current_path(ec);
  candidates.push_back(cwd / "models");
  fs::path exe = fs::path(exeDir());
  candidates.push_back(exe / "models");
  candidates.push_back(exe / ".." / "models");
  candidates.push_back(exe / ".." / ".." / ".." / "models");
  candidates.push_back(exe / ".." / ".." / ".." / ".." / "models");
  for (const auto& c : candidates) {
    if (fs::exists(c / "ocr" / "det.onnx", ec)) {
      return wideToUtf8(fs::weakly_canonical(c, ec).wstring());
    }
  }
  return wideToUtf8((cwd / "models").wstring());
}

}  // namespace util

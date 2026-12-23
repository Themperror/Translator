#pragma once

#include <cstdint>
#include <string>

namespace util {

std::string wideToUtf8(const std::wstring& w);
std::wstring utf8ToWide(const std::string& s);

int64_t nowMs();
std::string trim(const std::string& s);
std::string lower(std::string s);
std::string formatMs(double ms);
std::string format(const char* fmt, ...);

void logLine(const std::string& msg);

std::wstring exeDir();
std::string findModelsDir();

}  // namespace util

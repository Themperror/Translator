#include "gpu.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <string>

namespace {

using CuInitFn = int (*)(unsigned int);
using CuDeviceGetCountFn = int (*)(int*);
using CuDeviceGetFn = int (*)(int*, int);
using CuDeviceGetNameFn = int (*)(char*, int, int);
using CuDeviceTotalMemFn = int (*)(size_t*, int);

}  // namespace

bool forceCpuRequested() {
  const char* v = std::getenv("TRANSLATOR_FORCE_CPU");
  return v && v[0] && std::string(v) != "0";
}

GpuInfo detectCudaGpu() {
  GpuInfo info;
  HMODULE lib = LoadLibraryW(L"nvcuda.dll");
  if (!lib) return info;
  auto cuInit = reinterpret_cast<CuInitFn>(GetProcAddress(lib, "cuInit"));
  auto cuDeviceGetCount = reinterpret_cast<CuDeviceGetCountFn>(GetProcAddress(lib, "cuDeviceGetCount"));
  auto cuDeviceGet = reinterpret_cast<CuDeviceGetFn>(GetProcAddress(lib, "cuDeviceGet"));
  auto cuDeviceGetName = reinterpret_cast<CuDeviceGetNameFn>(GetProcAddress(lib, "cuDeviceGetName"));
  auto cuDeviceTotalMem =
      reinterpret_cast<CuDeviceTotalMemFn>(GetProcAddress(lib, "cuDeviceTotalMem_v2"));
  if (!cuDeviceTotalMem) {
    cuDeviceTotalMem = reinterpret_cast<CuDeviceTotalMemFn>(GetProcAddress(lib, "cuDeviceTotalMem"));
  }
  if (!cuInit || !cuDeviceGetCount || !cuDeviceGet || !cuDeviceGetName || !cuDeviceTotalMem) {
    FreeLibrary(lib);
    return info;
  }
  if (cuInit(0) != 0) {
    FreeLibrary(lib);
    return info;
  }
  int count = 0;
  if (cuDeviceGetCount(&count) != 0 || count <= 0) {
    FreeLibrary(lib);
    return info;
  }
  info.deviceCount = count;
  uint64_t bestTotal = 0;
  for (int i = 0; i < count; ++i) {
    int dev = 0;
    if (cuDeviceGet(&dev, i) != 0) continue;
    char name[256] = {0};
    cuDeviceGetName(name, (int)sizeof(name), dev);
    size_t total = 0;
    if (cuDeviceTotalMem(&total, dev) != 0) total = 0;
    uint64_t totalMB = (uint64_t)(total / (1024ull * 1024ull));
    if (totalMB >= bestTotal) {
      bestTotal = totalMB;
      info.deviceIndex = i;
      info.totalVramMB = totalMB;
      info.deviceName = name;
    }
  }
  FreeLibrary(lib);
  // Hy-MT2 Q4 (~1.1 GB weights + KV/compute) needs roughly 1.8-2 GB free VRAM.
  info.cudaUsable = info.deviceCount > 0 && info.totalVramMB >= 1800;
  return info;
}

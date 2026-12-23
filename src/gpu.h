#pragma once

#include <cstdint>
#include <string>

struct GpuInfo {
  bool cudaUsable = false;
  int deviceCount = 0;
  int deviceIndex = 0;
  uint64_t totalVramMB = 0;
  std::string deviceName;
};

// Queries the NVIDIA driver (nvcuda.dll) at runtime. Safe to call even when no
// NVIDIA GPU or driver is present.
GpuInfo detectCudaGpu();
bool forceCpuRequested();

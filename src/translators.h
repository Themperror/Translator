#pragma once

#include <memory>

#include "translator.h"

std::unique_ptr<ITranslator> createNllbTranslator(int threads = 4, bool useCuda = false);
// gpuLayers: -1 = offload all layers (GPU if available), 0 = CPU only.
std::unique_ptr<ITranslator> createLlamaTranslator(int gpuLayers = -1, int ctxSize = 2048);

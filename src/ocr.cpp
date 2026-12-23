#include "ocr.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "util.h"

namespace {

constexpr float kDetThresh = 0.3f;
constexpr float kBoxThresh = 0.6f;
constexpr float kUnclipRatio = 1.5f;
constexpr int kDetLimit = 960;
constexpr int kRecHeight = 48;

void appendUtf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back((char)cp);
  } else if (cp <= 0x7FF) {
    out.push_back((char)(0xC0 | (cp >> 6)));
    out.push_back((char)(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back((char)(0xE0 | (cp >> 12)));
    out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back((char)(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back((char)(0xF0 | (cp >> 18)));
    out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back((char)(0x80 | (cp & 0x3F)));
  }
}

std::vector<std::string> readDict(const std::string& path) {
  std::vector<std::string> dict;
  std::ifstream f(std::filesystem::path(util::utf8ToWide(path)));
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::istringstream iss(line);
    std::string token;
    std::string value;
    while (iss >> token) {
      uint32_t cp = (uint32_t)std::strtoul(token.c_str(), nullptr, 16);
      appendUtf8(value, cp);
    }
    dict.push_back(std::move(value));
  }
  return dict;
}

inline void sampleBilinear(const Image& img, float fx, float fy, int cx0, int cy0, int cx1, int cy1, float outBgr[3]) {
  // fx/fy are continuous source coordinates (pixel centers at integers).
  fx = std::clamp(fx, (float)cx0, (float)std::max(cx0, cx1 - 1));
  fy = std::clamp(fy, (float)cy0, (float)std::max(cy0, cy1 - 1));
  int x0 = (int)std::floor(fx);
  int y0 = (int)std::floor(fy);
  int x1 = std::min(x0 + 1, cx1 - 1);
  int y1 = std::min(y0 + 1, cy1 - 1);
  x0 = std::clamp(x0, cx0, cx1 - 1);
  y0 = std::clamp(y0, cy0, cy1 - 1);
  float ax = fx - x0;
  float ay = fy - y0;
  const uint8_t* p00 = img.pixel(x0, y0);
  const uint8_t* p10 = img.pixel(x1, y0);
  const uint8_t* p01 = img.pixel(x0, y1);
  const uint8_t* p11 = img.pixel(x1, y1);
  for (int c = 0; c < 3; ++c) {
    float v0 = p00[c] * (1.0f - ax) + p10[c] * ax;
    float v1 = p01[c] * (1.0f - ax) + p11[c] * ax;
    outBgr[c] = v0 * (1.0f - ay) + v1 * ay;
  }
}

struct RecResult {
  std::string text;
  float confidence = 0.0f;
};

struct DetBox {
  int x = 0, y = 0, w = 0, h = 0;
  float score = 0.0f;
};

}  // namespace

struct PpOcrImpl {
  Ort::Env env;
  std::unique_ptr<Ort::Session> det;
  std::unique_ptr<Ort::Session> recCh;
  std::unique_ptr<Ort::Session> recKo;
  std::unique_ptr<Ort::Session> recLatin;
  std::string detInput, detOutput;
  std::string recChInput, recChOutput;
  std::string recKoInput, recKoOutput;
  std::string recLatinInput, recLatinOutput;
  std::vector<std::string> dictCh, dictKo, dictLatin;
  bool loaded = false;

  PpOcrImpl() : env(ORT_LOGGING_LEVEL_ERROR, "translator-ocr") {}
};

PpOcr::PpOcr() : impl_(std::make_unique<PpOcrImpl>()) {}
PpOcr::~PpOcr() = default;

bool PpOcr::loaded() const { return impl_ && impl_->loaded; }

static std::unique_ptr<Ort::Session> createSession(Ort::Env& env, const std::string& path, std::string& err) {
  Ort::SessionOptions opts;
  opts.SetIntraOpNumThreads(4);
  opts.SetInterOpNumThreads(1);
  opts.SetExecutionMode(ORT_SEQUENTIAL);
  opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
  opts.SetLogSeverityLevel(3);
  std::wstring wpath = util::utf8ToWide(path);
  try {
    return std::make_unique<Ort::Session>(env, wpath.c_str(), opts);
  } catch (const std::exception& e) {
    err = util::format("failed to load %s: %s", path.c_str(), e.what());
    return nullptr;
  }
}

bool PpOcr::load(const std::string& modelsDir, std::string& err) {
  if (impl_->loaded) return true;
  const std::filesystem::path dir = std::filesystem::path(util::utf8ToWide(modelsDir)) / "ocr";
  auto exists = [&](const char* name) {
    std::error_code ec;
    return std::filesystem::exists(dir / name, ec);
  };
  if (!exists("det.onnx") || !exists("rec_ch.onnx")) {
    err = "OCR models not found in " + util::wideToUtf8(dir.wstring()) +
          " (run scripts/fetch_models.py ocr)";
    return false;
  }
  try {
    Ort::AllocatorWithDefaultOptions alloc;
    impl_->det = createSession(impl_->env, util::wideToUtf8((dir / "det.onnx").wstring()), err);
    if (!impl_->det) return false;
    impl_->recCh = createSession(impl_->env, util::wideToUtf8((dir / "rec_ch.onnx").wstring()), err);
    if (!impl_->recCh) return false;
    if (exists("rec_ko.onnx")) {
      std::string koErr;
      impl_->recKo = createSession(impl_->env, util::wideToUtf8((dir / "rec_ko.onnx").wstring()), koErr);
      if (!impl_->recKo) {
        util::logLine("OCR: Korean model unavailable: " + koErr);
      }
    }
    if (exists("rec_latin.onnx")) {
      std::string latinErr;
      impl_->recLatin = createSession(impl_->env, util::wideToUtf8((dir / "rec_latin.onnx").wstring()), latinErr);
      if (!impl_->recLatin) {
        util::logLine("OCR: Latin model unavailable: " + latinErr);
      }
    }
    impl_->detInput = impl_->det->GetInputNameAllocated(0, alloc).get();
    impl_->detOutput = impl_->det->GetOutputNameAllocated(0, alloc).get();
    impl_->recChInput = impl_->recCh->GetInputNameAllocated(0, alloc).get();
    impl_->recChOutput = impl_->recCh->GetOutputNameAllocated(0, alloc).get();
    if (impl_->recKo) {
      impl_->recKoInput = impl_->recKo->GetInputNameAllocated(0, alloc).get();
      impl_->recKoOutput = impl_->recKo->GetOutputNameAllocated(0, alloc).get();
    }
    if (impl_->recLatin) {
      impl_->recLatinInput = impl_->recLatin->GetInputNameAllocated(0, alloc).get();
      impl_->recLatinOutput = impl_->recLatin->GetOutputNameAllocated(0, alloc).get();
    }
    impl_->dictCh = readDict(util::wideToUtf8((dir / "rec_ch.dict.txt").wstring()));
    if (impl_->dictCh.empty()) {
      err = "missing or empty rec_ch.dict.txt (run scripts/fetch_models.py ocr)";
      return false;
    }
    if (impl_->recKo) {
      impl_->dictKo = readDict(util::wideToUtf8((dir / "rec_ko.dict.txt").wstring()));
      if (impl_->dictKo.empty()) impl_->recKo.reset();
    }
    if (impl_->recLatin) {
      impl_->dictLatin = readDict(util::wideToUtf8((dir / "rec_latin.dict.txt").wstring()));
      if (impl_->dictLatin.empty()) impl_->recLatin.reset();
    }
  } catch (const std::exception& e) {
    err = std::string("OCR init failed: ") + e.what();
    return false;
  }
  impl_->loaded = true;
  util::logLine(util::format("OCR loaded (ch dict=%zu, ko dict=%zu, latin dict=%zu)", impl_->dictCh.size(),
                             impl_->dictKo.size(), impl_->dictLatin.size()));
  return true;
}

namespace {

std::vector<DetBox> runDetect(PpOcrImpl& impl, const Image& img, int& outH, int& outW) {
  const int w = img.width, h = img.height;
  const float ratio = std::min(1.0f, (float)kDetLimit / (float)std::max(w, h));
  const int rw = std::max(32, (int)std::lround(w * ratio / 32.0f) * 32);
  const int rh = std::max(32, (int)std::lround(h * ratio / 32.0f) * 32);
  const size_t plane = (size_t)rw * (size_t)rh;
  std::vector<float> tensor(3 * plane, 0.0f);
  const float mean[3] = {0.485f, 0.456f, 0.406f};
  const float stdv[3] = {0.229f, 0.224f, 0.225f};
  for (int y = 0; y < rh; ++y) {
    float fy = ((float)y + 0.5f) * (float)h / (float)rh - 0.5f;
    for (int x = 0; x < rw; ++x) {
      float fx = ((float)x + 0.5f) * (float)w / (float)rw - 0.5f;
      float bgr[3];
      sampleBilinear(img, fx, fy, 0, 0, w, h, bgr);
      size_t idx = (size_t)y * rw + x;
      for (int c = 0; c < 3; ++c) {
        tensor[(size_t)c * plane + idx] = (bgr[c] / 255.0f - mean[c]) / stdv[c];
      }
    }
  }
  Ort::MemoryInfo memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
  int64_t dims[4] = {1, 3, rh, rw};
  Ort::Value input = Ort::Value::CreateTensor<float>(memInfo, tensor.data(), tensor.size(), dims, 4);
  const char* inputNames[] = {impl.detInput.c_str()};
  const char* outputNames[] = {impl.detOutput.c_str()};
  auto outputs = impl.det->Run(Ort::RunOptions{nullptr}, inputNames, &input, 1, outputNames, 1);
  auto shape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
  if (shape.size() < 3) throw std::runtime_error("unexpected det output shape");
  const int ph = (int)shape[shape.size() - 2];
  const int pw = (int)shape[shape.size() - 1];
  outH = ph;
  outW = pw;
  const float* prob = outputs[0].GetTensorData<float>();
  const size_t total = (size_t)ph * (size_t)pw;
  std::vector<uint8_t> mask(total, 0);
  for (size_t i = 0; i < total; ++i) mask[i] = prob[i] > kDetThresh ? 1 : 0;

  std::vector<uint8_t> visited(total, 0);
  std::vector<int> queue;
  queue.reserve(4096);
  std::vector<DetBox> boxes;
  const float sx = (float)w / (float)pw;
  const float sy = (float)h / (float)ph;
  for (int y = 0; y < ph; ++y) {
    for (int x = 0; x < pw; ++x) {
      size_t start = (size_t)y * pw + x;
      if (!mask[start] || visited[start]) continue;
      queue.clear();
      queue.push_back((int)start);
      visited[start] = 1;
      size_t head = 0;
      int minx = x, maxx = x, miny = y, maxy = y;
      int area = 0;
      double sum = 0.0;
      while (head < queue.size()) {
        int idx = queue[head++];
        int cy = idx / pw;
        int cx = idx % pw;
        ++area;
        sum += prob[idx];
        minx = std::min(minx, cx);
        maxx = std::max(maxx, cx);
        miny = std::min(miny, cy);
        maxy = std::max(maxy, cy);
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            int nx = cx + dx, ny = cy + dy;
            if (nx < 0 || ny < 0 || nx >= pw || ny >= ph) continue;
            size_t ni = (size_t)ny * pw + nx;
            if (mask[ni] && !visited[ni]) {
              visited[ni] = 1;
              queue.push_back((int)ni);
            }
          }
        }
      }
      int bw = maxx - minx + 1;
      int bh = maxy - miny + 1;
      if (bw < 3 || bh < 3 || area < 6) continue;
      float score = (float)(sum / area);
      if (score < kBoxThresh) continue;
      float perim = 2.0f * (float)(bw + bh);
      float dist = (float)area * kUnclipRatio / std::max(perim, 1.0f);
      float fx0 = std::max(0.0f, (float)minx - dist) * sx;
      float fy0 = std::max(0.0f, (float)miny - dist) * sy;
      float fx1 = std::min((float)pw, (float)(maxx + 1) + dist) * sx;
      float fy1 = std::min((float)ph, (float)(maxy + 1) + dist) * sy;
      int ix0 = std::clamp((int)std::lround(fx0), 0, w);
      int iy0 = std::clamp((int)std::lround(fy0), 0, h);
      int ix1 = std::clamp((int)std::lround(fx1), 0, w);
      int iy1 = std::clamp((int)std::lround(fy1), 0, h);
      if (ix1 - ix0 < 4 || iy1 - iy0 < 4) continue;
      DetBox b;
      b.x = ix0;
      b.y = iy0;
      b.w = ix1 - ix0;
      b.h = iy1 - iy0;
      b.score = score;
      boxes.push_back(b);
    }
  }
  std::stable_sort(boxes.begin(), boxes.end(), [](const DetBox& a, const DetBox& b) {
    int ra = a.y / 10, rb = b.y / 10;
    if (ra != rb) return ra < rb;
    return a.x < b.x;
  });
  return boxes;
}

RecResult runRec(Ort::Session& session, const std::string& inputName, const std::string& outputName,
                 const std::vector<std::string>& dict, const Image& img, const DetBox& box) {
  RecResult result;
  const int x0 = box.x, y0 = box.y;
  const int x1 = std::min(img.width, box.x + box.w);
  const int y1 = std::min(img.height, box.y + box.h);
  const int cw = x1 - x0;
  const int ch = y1 - y0;
  if (cw <= 0 || ch <= 0) return result;
  int nw = std::max(1, (int)std::lround((double)cw * kRecHeight / (double)ch));
  if (nw > 3200) nw = 3200;
  const int inputW = std::max(320, nw);
  const size_t plane = (size_t)kRecHeight * (size_t)inputW;
  std::vector<float> tensor(3 * plane, 0.0f);
  for (int y = 0; y < kRecHeight; ++y) {
    float fy = y0 + (((float)y + 0.5f) * (float)ch / (float)kRecHeight - 0.5f);
    for (int x = 0; x < nw; ++x) {
      float fx = x0 + (((float)x + 0.5f) * (float)cw / (float)nw - 0.5f);
      float bgr[3];
      sampleBilinear(img, fx, fy, x0, y0, x1, y1, bgr);
      size_t idx = (size_t)y * inputW + x;
      for (int c = 0; c < 3; ++c) {
        tensor[(size_t)c * plane + idx] = bgr[c] / 127.5f - 1.0f;
      }
    }
  }
  Ort::MemoryInfo memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
  int64_t dims[4] = {1, 3, kRecHeight, inputW};
  Ort::Value input = Ort::Value::CreateTensor<float>(memInfo, tensor.data(), tensor.size(), dims, 4);
  const char* inputNames[] = {inputName.c_str()};
  const char* outputNames[] = {outputName.c_str()};
  auto outputs = session.Run(Ort::RunOptions{nullptr}, inputNames, &input, 1, outputNames, 1);
  auto shape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
  if (shape.size() < 2) return result;
  int T = 0, C = 0;
  if (shape.size() == 3) {
    T = (int)shape[1];
    C = (int)shape[2];
  } else {
    T = (int)shape[0];
    C = (int)shape[1];
  }
  const float* out = outputs[0].GetTensorData<float>();
  const int dictSize = (int)dict.size();
  int prev = -1;
  double confSum = 0.0;
  int confCount = 0;
  std::string text;
  for (int t = 0; t < T; ++t) {
    const float* row = out + (size_t)t * C;
    int best = 0;
    float bestVal = row[0];
    for (int c = 1; c < C; ++c) {
      if (row[c] > bestVal) {
        bestVal = row[c];
        best = c;
      }
    }
    if (best == prev) continue;
    prev = best;
    if (best == 0) continue;
    if (best <= dictSize) {
      text += dict[best - 1];
    } else if (best == dictSize + 1) {
      text += ' ';
    } else {
      continue;
    }
    confSum += bestVal;
    ++confCount;
  }
  result.text = util::trim(text);
  result.confidence = confCount > 0 ? (float)(confSum / confCount) : 0.0f;
  return result;
}

}  // namespace

OcrResult PpOcr::recognize(const Image& image, const std::string& sourceMode) {
  OcrResult result;
  if (!impl_ || !impl_->loaded) {
    result.error = "OCR not loaded";
    return result;
  }
  if (image.empty()) {
    result.error = "empty image";
    return result;
  }
  try {
    int64_t t0 = util::nowMs();
    int ph = 0, pw = 0;
    auto boxes = runDetect(*impl_, image, ph, pw);
    int64_t t1 = util::nowMs();
    result.detMs = (double)(t1 - t0);
    const std::string mode = util::lower(sourceMode);
    for (const auto& box : boxes) {
      RecResult best;
      if (mode == "ko" && impl_->recKo) {
        best = runRec(*impl_->recKo, impl_->recKoInput, impl_->recKoOutput, impl_->dictKo, image, box);
      } else if ((mode == "fr" || mode == "de" || mode == "es" || mode == "euro") && impl_->recLatin) {
        best = runRec(*impl_->recLatin, impl_->recLatinInput, impl_->recLatinOutput, impl_->dictLatin, image, box);
      } else {
        best = runRec(*impl_->recCh, impl_->recChInput, impl_->recChOutput, impl_->dictCh, image, box);
        if ((mode == "auto" || mode == "asian") && (impl_->recKo || impl_->recLatin)) {
          Script s = lang::detectScript(best.text);
          if (best.text.empty() || s == Script::Unknown || s == Script::English) {
            RecResult ko;
            RecResult latin;
            if (impl_->recKo) {
              ko = runRec(*impl_->recKo, impl_->recKoInput, impl_->recKoOutput, impl_->dictKo, image, box);
            }
            if (mode == "auto" && impl_->recLatin) {
              latin = runRec(*impl_->recLatin, impl_->recLatinInput, impl_->recLatinOutput, impl_->dictLatin, image,
                             box);
            }
            Script ks = lang::detectScript(ko.text);
            Script ls = lang::detectScript(latin.text);
            bool koOk = !ko.text.empty() && ks == Script::Korean &&
                        (best.text.empty() || (s == Script::Unknown ? ko.confidence > 0.3f
                                                                   : ko.confidence > best.confidence + 0.02f));
            bool latinOk = !latin.text.empty() && ls == Script::English &&
                           (best.text.empty() || (s == Script::Unknown ? latin.confidence > 0.3f
                                                                      : latin.confidence > best.confidence + 0.02f));
            if (koOk) best = ko;
            else if (latinOk) best = latin;
          }
        }
      }
      if (best.text.empty() || best.confidence < 0.25f) continue;
      OcrLine line;
      line.box = Rect{box.x, box.y, box.w, box.h};
      line.text = best.text;
      line.confidence = best.confidence;
      line.script = lang::detectScript(best.text);
      result.lines.push_back(std::move(line));
    }
    result.recMs = (double)(util::nowMs() - t1);
  } catch (const std::exception& e) {
    result.error = std::string("OCR failed: ") + e.what();
  }
  return result;
}

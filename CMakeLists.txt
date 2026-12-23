cmake_minimum_required(VERSION 3.24)
project(Translator LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)

option(TRANSLATOR_ENABLE_CUDA "Include CUDA backends (auto-detected at runtime)" ON)
option(TRANSLATOR_BUNDLE_CUDA_DLLS "Copy cuBLAS/CUDA runtime DLLs next to executables" ON)
option(TRANSLATOR_ENABLE_VULKAN "Build llama.cpp with Vulkan support" OFF)
option(TRANSLATOR_BUILD_APP "Build the Windows overlay application" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Single build: include CUDA support when the toolkit is available on the build
# machine. The application detects at runtime whether a usable NVIDIA GPU is
# present and otherwise falls back to CPU automatically.
set(TRANSLATOR_CUDA_ACTIVE OFF)
if(TRANSLATOR_ENABLE_CUDA)
  find_package(CUDAToolkit QUIET)
  if(CUDAToolkit_FOUND)
    set(TRANSLATOR_CUDA_ACTIVE ON)
    if(NOT CMAKE_CUDA_ARCHITECTURES)
      # Turing (GTX 16xx), Ampere (RTX 30xx), Ada (RTX 40xx), Blackwell (RTX 50xx).
      # Override with -DCMAKE_CUDA_ARCHITECTURES=... for other GPUs.
      set(CMAKE_CUDA_ARCHITECTURES "75;86;89;120" CACHE STRING "" FORCE)
    endif()
    message(STATUS "CUDA toolkit ${CUDAToolkit_VERSION} found; CUDA backends enabled (auto-detected at runtime)")
  else()
    message(STATUS "CUDA toolkit not found; building CPU-only (runtime GPU auto-detect disabled)")
  endif()
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

if(MSVC)
  # Keep host-only flags out of nvcc's command line (CUDA builds).
  add_compile_options(
    "$<$<COMPILE_LANGUAGE:CXX>:/utf-8>"
    "$<$<COMPILE_LANGUAGE:CXX>:/MP>"
    "$<$<COMPILE_LANGUAGE:C>:/utf-8>")
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
endif()

include(FetchContent)

# ---------------------------------------------------------------------------
# ONNX Runtime (prebuilt, CPU)
# ---------------------------------------------------------------------------
set(ORT_VERSION "1.32.0" CACHE STRING "ONNX Runtime version")
set(ORT_ROOT "${CMAKE_BINARY_DIR}/_deps/onnxruntime-win-x64-${ORT_VERSION}")
if(NOT EXISTS "${ORT_ROOT}/include/onnxruntime_cxx_api.h")
  message(STATUS "Downloading ONNX Runtime ${ORT_VERSION}...")
  set(ORT_ZIP "${CMAKE_BINARY_DIR}/_deps/onnxruntime-win-x64-${ORT_VERSION}.zip")
  file(DOWNLOAD
    "https://github.com/microsoft/onnxruntime/releases/download/v${ORT_VERSION}/onnxruntime-win-x64-${ORT_VERSION}.zip"
    "${ORT_ZIP}" SHOW_PROGRESS STATUS ORT_STATUS TLS_VERIFY ON)
  list(GET ORT_STATUS 0 ORT_CODE)
  if(NOT ORT_CODE EQUAL 0)
    message(FATAL_ERROR "Failed to download ONNX Runtime: ${ORT_STATUS}")
  endif()
  file(ARCHIVE_EXTRACT INPUT "${ORT_ZIP}" DESTINATION "${CMAKE_BINARY_DIR}/_deps")
endif()
if(NOT EXISTS "${ORT_ROOT}/include/onnxruntime_cxx_api.h")
  message(FATAL_ERROR "ONNX Runtime headers not found under ${ORT_ROOT}")
endif()
add_library(onnxruntime SHARED IMPORTED)
set_target_properties(onnxruntime PROPERTIES
  IMPORTED_IMPLIB "${ORT_ROOT}/lib/onnxruntime.lib"
  IMPORTED_LOCATION "${ORT_ROOT}/lib/onnxruntime.dll"
  INTERFACE_INCLUDE_DIRECTORIES "${ORT_ROOT}/include")

# ---------------------------------------------------------------------------
# Third-party dependencies (static)
# ---------------------------------------------------------------------------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# SentencePiece 0.2.0 (self-contained, no Abseil dependency)
set(SPM_ENABLE_SHARED OFF CACHE BOOL "" FORCE)
set(SPM_ENABLE_TCMALLOC OFF CACHE BOOL "" FORCE)
set(SPM_BUILD_TEST OFF CACHE BOOL "" FORCE)
set(SPM_ENABLE_BENCHMARK OFF CACHE BOOL "" FORCE)
FetchContent_Declare(sentencepiece
  URL https://github.com/google/sentencepiece/archive/refs/tags/v0.2.0.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(sentencepiece)

# fastText (language identification, lid.176.ftz)
FetchContent_Declare(fasttext
  URL https://github.com/facebookresearch/fastText/archive/1142dc4c4ecbc19cc16eee5cdd28472e689267e6.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR _no_cmake)
FetchContent_MakeAvailable(fasttext)
add_library(fasttext_lib STATIC
  "${fasttext_SOURCE_DIR}/src/args.cc"
  "${fasttext_SOURCE_DIR}/src/autotune.cc"
  "${fasttext_SOURCE_DIR}/src/densematrix.cc"
  "${fasttext_SOURCE_DIR}/src/dictionary.cc"
  "${fasttext_SOURCE_DIR}/src/fasttext.cc"
  "${fasttext_SOURCE_DIR}/src/loss.cc"
  "${fasttext_SOURCE_DIR}/src/matrix.cc"
  "${fasttext_SOURCE_DIR}/src/meter.cc"
  "${fasttext_SOURCE_DIR}/src/model.cc"
  "${fasttext_SOURCE_DIR}/src/productquantizer.cc"
  "${fasttext_SOURCE_DIR}/src/quantmatrix.cc"
  "${fasttext_SOURCE_DIR}/src/utils.cc"
  "${fasttext_SOURCE_DIR}/src/vector.cc")
target_include_directories(fasttext_lib PUBLIC "${fasttext_SOURCE_DIR}/src")
if(MSVC)
  target_compile_options(fasttext_lib PRIVATE /wd4244 /wd4267 /wd4018 /wd4996)
endif()

# CTranslate2 4.9.4 (CPU, bundled Ruy int8/fp32 GEMM)
set(WITH_MKL OFF CACHE BOOL "" FORCE)
set(WITH_DNNL OFF CACHE BOOL "" FORCE)
set(WITH_OPENBLAS OFF CACHE BOOL "" FORCE)
set(WITH_RUY ON CACHE BOOL "" FORCE)
set(WITH_CUDA ${TRANSLATOR_CUDA_ACTIVE} CACHE BOOL "" FORCE)
set(WITH_CUDNN OFF CACHE BOOL "" FORCE)
set(CUDA_DYNAMIC_LOADING ${TRANSLATOR_CUDA_ACTIVE} CACHE BOOL "" FORCE)
set(WITH_HIP OFF CACHE BOOL "" FORCE)
set(WITH_MPS OFF CACHE BOOL "" FORCE)
set(BUILD_CLI OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(OPENMP_RUNTIME COMP CACHE STRING "" FORCE)
# CTranslate2 forces the static CRT (/MT) for static builds; build it shared (/MD)
# so it matches llama.cpp, SentencePiece and our own targets.
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
set(CT2_SUBMODULES "third_party/spdlog;third_party/cpu_features;third_party/ruy")
if(TRANSLATOR_CUDA_ACTIVE)
  list(APPEND CT2_SUBMODULES "third_party/cutlass;third_party/thrust")
endif()
FetchContent_Declare(ctranslate2
  GIT_REPOSITORY https://github.com/OpenNMT/CTranslate2.git
  GIT_TAG v4.9.4
  GIT_SHALLOW TRUE
  GIT_SUBMODULES ${CT2_SUBMODULES})
FetchContent_MakeAvailable(ctranslate2)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# llama.cpp (pinned commit, used for Hy-MT2)
set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_APP OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_HTML OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_COMMON OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_IS_DEV OFF CACHE BOOL "" FORCE)
set(LLAMA_CURL OFF CACHE BOOL "" FORCE)
set(GGML_CUDA ${TRANSLATOR_CUDA_ACTIVE} CACHE BOOL "" FORCE)
set(GGML_VULKAN ${TRANSLATOR_ENABLE_VULKAN} CACHE BOOL "" FORCE)
set(GGML_CUDA_NCCL OFF CACHE BOOL "" FORCE)
set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
FetchContent_Declare(llama_cpp
  URL https://github.com/ggml-org/llama.cpp/archive/fb681a34c587db77a4b64006448270ae4df033ff.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(llama_cpp)

# ---------------------------------------------------------------------------
# Core library (OCR + translation)
# ---------------------------------------------------------------------------
add_library(translator_core STATIC
  src/image.cpp
  src/util.cpp
  src/gpu.cpp
  src/langid.cpp
  src/ocr.cpp
  src/translator_ct2.cpp
  src/translator_llama.cpp)
target_include_directories(translator_core PUBLIC src)
target_include_directories(translator_core PRIVATE
  "${sentencepiece_SOURCE_DIR}/src"
  "${sentencepiece_BINARY_DIR}")
target_link_libraries(translator_core PUBLIC onnxruntime ctranslate2 sentencepiece llama fasttext_lib)
target_compile_options(translator_core PRIVATE /wd4996)
if(MSVC)
  target_compile_options(translator_core PRIVATE /wd4244 /wd4267 /wd4996)
endif()

# Copy ONNX Runtime DLLs next to executables.
file(GLOB ORT_DLLS "${ORT_ROOT}/lib/*.dll")

# Locate CUDA runtime DLLs needed by the GPU backends (cuBLAS, cuBLASLt, and
# possibly cudart). They are delay-loaded/bundled so the same executable starts
# and runs on CPU-only machines without CUDA installed.
set(TRANSLATOR_CUDA_RUNTIME_DLLS "")
set(TRANSLATOR_CUDA_DELAY_DLLS "")
if(TRANSLATOR_CUDA_ACTIVE)
  foreach(_dir IN ITEMS "${CUDAToolkit_BIN_DIR}" "${CUDAToolkit_BIN_DIR}/x64")
    file(GLOB _cuda_dlls
      "${_dir}/cublas64_*.dll"
      "${_dir}/cublasLt64_*.dll"
      "${_dir}/cudart64_*.dll")
    foreach(_dll IN LISTS _cuda_dlls)
      list(APPEND TRANSLATOR_CUDA_RUNTIME_DLLS "${_dll}")
    endforeach()
  endforeach()
  list(REMOVE_DUPLICATES TRANSLATOR_CUDA_RUNTIME_DLLS)
  foreach(_dll IN LISTS TRANSLATOR_CUDA_RUNTIME_DLLS)
    get_filename_component(_name "${_dll}" NAME)
    if(_name MATCHES "^cublas")
      list(APPEND TRANSLATOR_CUDA_DELAY_DLLS "${_name}")
    endif()
  endforeach()
  list(REMOVE_DUPLICATES TRANSLATOR_CUDA_DELAY_DLLS)
  message(STATUS "CUDA runtime DLLs: ${TRANSLATOR_CUDA_RUNTIME_DLLS}")
endif()

function(translator_copy_runtime target)
  foreach(dll IN LISTS ORT_DLLS)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}" "$<TARGET_FILE_DIR:${target}>")
  endforeach()
  if(TARGET ctranslate2)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:ctranslate2>" "$<TARGET_FILE_DIR:${target}>")
  endif()
  if(TRANSLATOR_CUDA_ACTIVE)
    if(TRANSLATOR_BUNDLE_CUDA_DLLS)
      foreach(dll IN LISTS TRANSLATOR_CUDA_RUNTIME_DLLS)
        add_custom_command(TARGET ${target} POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}" "$<TARGET_FILE_DIR:${target}>")
      endforeach()
    endif()
    if(MSVC)
      foreach(name IN LISTS TRANSLATOR_CUDA_DELAY_DLLS)
        target_link_options(${target} PRIVATE "/DELAYLOAD:${name}")
      endforeach()
      target_link_libraries(${target} PRIVATE delayimp)
    endif()
  endif()
endfunction()

# ---------------------------------------------------------------------------
# CLI test tool
# ---------------------------------------------------------------------------
add_executable(translator_cli tools/translator_cli.cpp)
target_link_libraries(translator_cli PRIVATE translator_core windowscodecs ole32)
translator_copy_runtime(translator_cli)

# ---------------------------------------------------------------------------
# GUI overlay application
# ---------------------------------------------------------------------------
if(TRANSLATOR_BUILD_APP)
  add_executable(Translator WIN32
    src/main.cpp
    src/config.cpp
    src/window.cpp
    src/capture.cpp
    src/pipeline.cpp)
  target_link_libraries(Translator PRIVATE
    translator_core
    d3d11 dxgi d2d1 dwrite dcomp dwmapi windowscodecs
    ole32 shlwapi windowsapp user32 gdi32)
  translator_copy_runtime(Translator)
endif()

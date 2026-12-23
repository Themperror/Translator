# Translator

A Windows desktop overlay that captures text on screen, recognizes it with PP-OCRv5, detects the source language, and translates it into English directly over the original text. It is designed for reading Japanese, Korean, Chinese, and selected European languages in games, applications, documents, and other content that cannot easily be copied.

The program runs as a frameless, always-on-top, click-through overlay. You position and resize the overlay over the area you want translated; the region underneath is captured, OCR'd, translated, and redrawn in place while the original layout stays visible.

## Features

- In-place translation overlay with background sampling, so translated text blends into the underlying content.
- OCR through ONNX Runtime using PP-OCRv5 detection plus Chinese, Korean, and Latin recognition models.
- Source language identification using fastText `lid.176.ftz`, with script-based detection and a built-in heuristic fallback.
- Two translation backends:
  - **Hy-MT2-1.8B** (`llama.cpp`, GGUF, default)
  - **NLLB-200 600M** (`CTranslate2`, int8)
- Automatic NVIDIA CUDA detection with CPU fallback. The same executable runs on GPU and CPU-only machines.
- Automatic English translation. The interface cycles source language modes: Auto, Asian, Euro, JA, KO, ZH, FR, DE, ES.
- Guards against translating technical text such as DLL names, paths, identifiers, and versions.
- Cached translations, debounced screen polling, and live timing information in the status bar.
- Persisted window placement, backend, source mode, and model directory in `config.json`.
- Standalone CLI tool for testing OCR and both translation backends on an image file.

## Requirements

- Windows 10 or Windows 11, x64
- Visual Studio 2022 with the C++ desktop workload
- CMake 3.24 or newer
- Python 3.10 or newer (only for downloading models)
- Optional: NVIDIA CUDA Toolkit for GPU acceleration. Without it the project builds CPU-only.

## Quick start

```powershell
# 1. Download all models into .\models
python scripts\fetch_models.py all

# 2. Configure and build
cmake --preset windows
cmake --build --preset windows-release

# 3. Run
.\build\bin\Release\Translator.exe
```

For a guaranteed CPU-only build:

```powershell
cmake --preset windows-cpu
cmake --build --preset windows-cpu-release
```

To create a self-contained Windows package (label `dist\Translator`):

```powershell
.\scripts\package.ps1
# or create dist\Translator-win64.zip as well
.\scripts\package.ps1 -Zip
```

To preview the overlay without loading models:

```powershell
.\build\bin\Release\Translator.exe --demo
```

## Models

Models are not stored in this repository. Download them with:

```powershell
python scripts\fetch_models.py all
```

You can also fetch individual groups:

```powershell
python scripts\fetch_models.py ocr
python scripts\fetch_models.py langid
python scripts\fetch_models.py nllb
python scripts\fetch_models.py hymt2
```

Expected layout:

```text
models/
  ocr/
    det.onnx                  # PP-OCRv5 text detector
    rec_ch.onnx               # Chinese recognition
    rec_ch.dict.txt
    rec_ko.onnx               # Korean recognition (optional)
    rec_ko.dict.txt
    rec_latin.onnx            # Latin recognition (optional)
    rec_latin.dict.txt
  langid/
    lid.176.ftz               # fastText language identification
  hymt2/
    Hy-MT2-1.8B-Q4_K_M.gguf   # default LLM translator
  nllb/
    model/
      config.json
      model.bin
      shared_vocabulary.txt
    flores200_sacrebleu_tokenizer_spm.model
```

The model directory is found automatically relative to the executable or working directory. To override it, set `TRANSLATOR_MODELS` or `"modelsDir"` in `config.json`.

## Using the overlay

The top bar contains four controls:

| Control | Action |
|---|---|
| `Refresh` | Re-capture and re-translate the current region. Also available with `Ctrl+Alt+R` or `F5` when the overlay is focused. |
| Backend button (`Hy-MT2` / `NLLB`) | Switch translation backend. The model is reloaded on demand. |
| `Src: ...` | Left-click cycles source mode forward: Auto, Asian, Euro, JA, KO, ZH, FR, DE, ES. Right-click cycles backward. |
| `X` | Quit the application. |

Move or resize the overlay to change the captured region. While the overlay is being moved or resized, capture pauses. The overlay is click-through outside its title bar and controls, so the application underneath remains usable.

Source modes:

- **Auto**: translates any detected non-English language with sufficient confidence.
- **Asian**: CJK scripts only (Japanese, Korean, Chinese).
- **Euro**: selected European languages only (French, German, Spanish, etc.).
- **JA / KO / ZH**: force the CJK source language.
- **FR / DE / ES**: force a Latin-script source language.

## Configuration

`config.json` is read from next to the executable or the current working directory. The application writes it back on exit.

```json
{
  "backend": "llm",
  "sourceMode": "auto",
  "gpuLayers": -1,
  "ctxSize": 2048,
  "pollIntervalMs": 350,
  "debounceMs": 200,
  "windowX": -1,
  "windowY": -1,
  "windowW": 680,
  "windowH": 420,
  "showTimings": true,
  "modelsDir": ""
}
```

- `backend`: `llm` for Hy-MT2, `nllb` for NLLB-200.
- `gpuLayers`: `-1` offloads all layers when a usable CUDA GPU is present, `0` forces CPU.
- `modelsDir`: empty means auto-detect.

Environment variables:

- `TRANSLATOR_MODELS`: override the models directory.
- `TRANSLATOR_FORCE_CPU`: force CPU execution.

Runtime logs are written to `translator.log` in the working directory.

## CLI tool

`translator_cli.exe` processes a single image and prints OCR lines and translations:

```powershell
.\build\bin\Release\translator_cli.exe screenshot.png --backend both --source auto --models .\models
```

Options:

- `--backend llm|nllb|both`
- `--models <dir>`
- `--source auto|asian|euro|ja|ko|zh|fr|de|es`
- `--cpu`
- `--gpu-layers <n>`
- `--no-translate`

## Adding models

The program currently resolves models by fixed paths and integrates each model family in its own source file. There are three common ways to add a model:

### 1. Replace an existing model with another compatible file

This requires no code changes.

- **Hy-MT2 / GGUF**: replace `models/hymt2/Hy-MT2-1.8B-Q4_K_M.gguf` with another GGUF quantization of the same model. The prompt format in `src/translator_llama.cpp` must still match the model's chat template.
- **NLLB / CTranslate2**: replace the files under `models/nllb/model/` and the SentencePiece tokenizer. The model must be a CTranslate2 translation model using the same NLLB language tokens and `eng_Latn` target prefix.
- **Language identification**: replace `models/langid/lid.176.ftz` with another fastText model using `__label__xx` labels.
- **OCR**: replace `rec_ch`, `rec_ko`, or `rec_latin` ONNX models and their dictionary files. New recognition models must use the same PP-OCRv5 input/output conventions expected by `src/ocr.cpp`.

### 2. Add another OCR language

Recognition for an additional script requires a small code change because the recognizer sessions are explicit:

1. Convert a PP-OCRv5 recognition model to ONNX.
2. Add the model to `OCR_FILES` in `scripts/fetch_models.py`.
3. Generate its dictionary. The `.dict.txt` format used here has one entry per line encoded as space-separated Unicode code points. `scripts/fetch_models.py` builds this from the model's `.yml` file with `yml_to_dict`.
4. Add the session, input/output names, dictionary, and selection logic in `src/ocr.cpp`.
5. Test with `translator_cli.exe --no-translate` on a sample image.

The text detector (`det.onnx`) is shared by all recognition languages.

### 3. Add a new translation model or backend

Translation backends implement the `ITranslator` interface in `src/translator.h`:

```cpp
class ITranslator {
 public:
  virtual ~ITranslator() = default;
  virtual const char* name() const = 0;
  virtual std::string device() const = 0;
  virtual bool load(const std::string& modelsDir, std::string& err) = 0;
  virtual std::vector<std::string> translate(
      const std::vector<std::string>& texts,
      const std::vector<std::string>& sourceLangs) = 0;
};
```

To add a backend:

1. Create a new source file such as `src/translator_mymodel.cpp`. Follow `src/translator_llama.cpp` for GGUF/llama.cpp models or `src/translator_ct2.cpp` for CTranslate2 models.
2. Implement `ITranslator::load()` to resolve your files under `modelsDir` and return a clear error if they are missing.
3. Implement `translate()` to translate each input line into English. `sourceLangs` contains ISO-style codes such as `ja`, `ko`, `zh`, `fr`, `de`, and `es`.
4. Add a factory declaration in `src/translators.h` and the implementation in your new file.
5. Add the file to `translator_core` in `CMakeLists.txt` and link any new library dependency there.
6. Wire the backend into `src/pipeline.cpp`, where `backendLabel()` and translator creation are handled.
7. Add the backend to `src/config.cpp`, `src/main.cpp`, and `src/window.cpp` if you want it selectable from the UI.
8. Add the model download URLs and expected paths to `scripts/fetch_models.py`.
9. Add the model files to `scripts/package.ps1` so packaged builds include them.
10. Test with `translator_cli.exe --backend <name>` before testing in the overlay.

For a model that uses a new source language, also add the language mapping in `src/lang.h` (`nllbCodeForLang`, `isEuroLang`, and related helpers) and the source-mode cycle in `src/main.cpp`.

For a llama.cpp-based GGUF model with a different prompt template, adjust `kBos`, `kUser`, `kAssistant`, the instruction text, and the model path in `src/translator_llama.cpp`. For a CTranslate2 model with a different tokenizer or target-language token, adjust `src/translator_ct2.cpp`.

### Model download script conventions

`scripts/fetch_models.py` is the single place to register downloadable model assets. Add a fetch function, an entry in `main()`, and use `download(url, dest, head_size(url))` so partial downloads are resumed safely and cached files are reused.

## Project layout

```text
src/
  main.cpp                application entry point and UI callbacks
  window.*                overlay window, Direct2D rendering, input handling
  capture.*               screen capture (DXGI)
  pipeline.*              capture -> OCR -> language ID -> translation loop
  ocr.*                   PP-OCRv5 ONNX detection and recognition
  langid.*                fastText language identification and fallback
  lang.h                  script and language utilities
  translator.h            translator interface
  translator_llama.cpp    Hy-MT2 via llama.cpp
  translator_ct2.cpp      NLLB-200 via CTranslate2
  config.*                config.json handling
  gpu.*                   CUDA GPU detection
  image.*                 image loading and sampling
  util.*                  paths, logging, formatting
tools/
  translator_cli.cpp      command-line OCR/translation test tool
scripts/
  fetch_models.py         model downloader
  package.ps1             Windows distribution packager
CMakeLists.txt            dependencies and build configuration
CMakePresets.json         Visual Studio 2022 presets
```

## License

MIT. See [LICENSE](LICENSE).

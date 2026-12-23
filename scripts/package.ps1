param([switch]$Zip)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root 'dist\Translator'
$build = Join-Path $root 'build\bin\Release'
$models = Join-Path $root 'models'

if (-not (Test-Path (Join-Path $build 'Translator.exe'))) {
  throw "Missing build output: $build\Translator.exe. Build the Translator target first."
}
if (-not (Test-Path (Join-Path $models 'hymt2\Hy-MT2-1.8B-Q4_K_M.gguf'))) {
  throw "Missing models. Run: python scripts\fetch_models.py all"
}

if (Test-Path $dist) { Remove-Item -Recurse -Force $dist }
New-Item -ItemType Directory -Force -Path $dist | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $dist 'models\ocr') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $dist 'models\hymt2') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $dist 'models\nllb\model') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $dist 'models\langid') | Out-Null

function Copy-Required([string]$source, [string]$destination) {
  if (-not (Test-Path -LiteralPath $source)) { throw "Required file not found: $source" }
  Copy-Item -LiteralPath $source -Destination $destination -Force
}

# Application and native runtime DLLs (CUDA libraries are delay-loaded and are
# only used when a usable NVIDIA GPU is detected at runtime).
$runtime = @(
  'Translator.exe',
  'ctranslate2.dll',
  'onnxruntime.dll',
  'onnxruntime_providers_shared.dll',
  'cublas64_13.dll',
  'cublasLt64_13.dll',
  'cudart64_13.dll'
)
foreach ($name in $runtime) {
  Copy-Required (Join-Path $build $name) (Join-Path $dist $name)
}

# Visual C++ runtime DLLs so the package runs without installing the VC++ redist.
$vsRoot = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath 2>$null
$crtNames = @('msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'vcomp140.dll')
foreach ($name in $crtNames) {
  $source = $null
  if ($vsRoot) {
    $redistRoot = Join-Path $vsRoot 'VC\Redist\MSVC'
    if (Test-Path $redistRoot) {
      $latest = Get-ChildItem $redistRoot -Directory | Sort-Object Name -Descending | Select-Object -First 1
      if ($latest) {
        $candidate = Get-ChildItem (Join-Path $latest.FullName 'x64') -Recurse -Filter $name -ErrorAction SilentlyContinue |
          Select-Object -First 1
        if ($candidate) { $source = $candidate.FullName }
      }
    }
  }
  if (-not $source) {
    $fallback = Join-Path $env:WINDIR "System32\$name"
    if (Test-Path $fallback) { $source = $fallback }
  }
  if ($source) {
    Copy-Item -LiteralPath $source -Destination (Join-Path $dist $name) -Force
  } else {
    Write-Warning "Could not locate $name; the target machine may need the VC++ 2015-2022 x64 redistributable."
  }
}

# OCR models and dictionaries (the .yml files are only used when generating the
# dictionaries and are not needed at runtime).
$ocrFiles = @(
  'det.onnx',
  'rec_ch.onnx', 'rec_ch.dict.txt',
  'rec_ko.onnx', 'rec_ko.dict.txt',
  'rec_latin.onnx', 'rec_latin.dict.txt'
)
foreach ($name in $ocrFiles) {
  Copy-Required (Join-Path $models "ocr\$name") (Join-Path $dist "models\ocr\$name")
}

# Translation models.
Copy-Required (Join-Path $models 'hymt2\Hy-MT2-1.8B-Q4_K_M.gguf') (Join-Path $dist 'models\hymt2\Hy-MT2-1.8B-Q4_K_M.gguf')
Copy-Required (Join-Path $models 'langid\lid.176.ftz') (Join-Path $dist 'models\langid\lid.176.ftz')
Copy-Required (Join-Path $models 'nllb\flores200_sacrebleu_tokenizer_spm.model') (Join-Path $dist 'models\nllb\flores200_sacrebleu_tokenizer_spm.model')
foreach ($name in @('config.json', 'model.bin', 'shared_vocabulary.txt')) {
  Copy-Required (Join-Path $models "nllb\model\$name") (Join-Path $dist "models\nllb\model\$name")
}

# Default configuration (models are auto-detected relative to the executable).
$config = @'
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
'@
Set-Content -Path (Join-Path $dist 'config.json') -Value $config -Encoding UTF8

$files = Get-ChildItem $dist -Recurse -File
$totalMB = [math]::Round(($files | Measure-Object Length -Sum).Sum / 1MB, 1)
Write-Host "Package ready: $dist"
Write-Host "Files: $($files.Count), total size: $totalMB MB"

if ($Zip) {
  $zipPath = Join-Path $root 'dist\Translator-win64.zip'
  if (Test-Path $zipPath) { Remove-Item -Force $zipPath }
  Compress-Archive -Path $dist -DestinationPath $zipPath -CompressionLevel Optimal
  Write-Host "Archive: $zipPath"
}

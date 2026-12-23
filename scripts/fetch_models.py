#!/usr/bin/env python3
"""Download offline models for Translator.

Usage: python scripts/fetch_models.py [all|ocr|nllb|hymt2]
"""
import argparse
import os
import re
import sys
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MODELS = ROOT / "models"
UA = {"User-Agent": "Translator-model-fetch/1.0"}

OCR_FILES = {
    "det.onnx": "https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_det_onnx/resolve/main/inference.onnx",
    "det.yml": "https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_det_onnx/resolve/main/inference.yml",
    "rec_ch.onnx": "https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_rec_onnx/resolve/main/inference.onnx",
    "rec_ch.yml": "https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_rec_onnx/resolve/main/inference.yml",
    "rec_ko.onnx": "https://huggingface.co/PaddlePaddle/korean_PP-OCRv5_mobile_rec_onnx/resolve/main/inference.onnx",
    "rec_ko.yml": "https://huggingface.co/PaddlePaddle/korean_PP-OCRv5_mobile_rec_onnx/resolve/main/inference.yml",
    "rec_latin.onnx": "https://huggingface.co/PaddlePaddle/latin_PP-OCRv5_mobile_rec_onnx/resolve/main/inference.onnx",
    "rec_latin.yml": "https://huggingface.co/PaddlePaddle/latin_PP-OCRv5_mobile_rec_onnx/resolve/main/inference.yml",
}

LANGID_MODEL = "https://dl.fbaipublicfiles.com/fasttext/supervised-models/lid.176.ftz"

NLLB_ZIP = "https://pretrained-nmt-models.s3.us-west-004.backblazeb2.com/CTranslate2/nllb/nllb-200_600M_int8_ct2.zip"
NLLB_SPM = "https://pretrained-nmt-models.s3.us-west-004.backblazeb2.com/CTranslate2/nllb/flores200_sacrebleu_tokenizer_spm.model"
HYMT2_GGUF = "https://huggingface.co/tencent/Hy-MT2-1.8B-GGUF/resolve/main/Hy-MT2-1.8B-Q4_K_M.gguf"


def download(url: str, dest: Path, expected_size: int | None = None) -> None:
    if dest.exists() and (expected_size is None or dest.stat().st_size == expected_size):
        print(f"ok (cached) {dest.relative_to(ROOT)}")
        return
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(dest.suffix + ".part")
    print(f"downloading {url}\n  -> {dest.relative_to(ROOT)}")
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=60) as resp, open(tmp, "wb") as f:
        total = int(resp.headers.get("Content-Length") or 0)
        done = 0
        next_report = 0
        while True:
            chunk = resp.read(1024 * 1024)
            if not chunk:
                break
            f.write(chunk)
            done += len(chunk)
            if total and done >= next_report:
                print(f"  {done / 1048576:.1f}/{total / 1048576:.1f} MiB ({done * 100 // total}%)")
                next_report = done + max(total // 10, 16 * 1048576)
    if expected_size is not None and tmp.stat().st_size != expected_size:
        tmp.unlink(missing_ok=True)
        raise RuntimeError(f"size mismatch for {url}: expected {expected_size}, got {tmp.stat().st_size}")
    tmp.replace(dest)
    print(f"done {dest.relative_to(ROOT)}")


def head_size(url: str) -> int | None:
    try:
        req = urllib.request.Request(url, method="HEAD", headers=UA)
        with urllib.request.urlopen(req, timeout=30) as resp:
            length = resp.headers.get("Content-Length")
            return int(length) if length else None
    except Exception:
        return None


def unescape_yaml_scalar(v: str) -> str:
    # Do not strip: the value itself may be whitespace (e.g. U+3000 or a space).
    if len(v) >= 2 and v[0] == "'" and v[-1] == "'":
        v = v[1:-1]
        v = v.replace("''", "'")
    elif len(v) >= 2 and v[0] == '"' and v[-1] == '"':
        v = v[1:-1]
    out = []
    i = 0
    while i < len(v):
        if v[i] == "\\" and i + 1 < len(v):
            c = v[i + 1]
            if c == "u" and i + 6 <= len(v):
                out.append(chr(int(v[i + 2:i + 6], 16)))
                i += 6
                continue
            if c == "U" and i + 10 <= len(v):
                out.append(chr(int(v[i + 2:i + 10], 16)))
                i += 10
                continue
            if c == "x" and i + 4 <= len(v):
                out.append(chr(int(v[i + 2:i + 4], 16)))
                i += 4
                continue
            mapping = {"n": "\n", "t": "\t", "r": "\r", "\\": "\\", "'": "'", '"': '"', "0": "\0"}
            out.append(mapping.get(c, c))
            i += 2
            continue
        out.append(v[i])
        i += 1
    return "".join(out)


def yml_to_dict(yml_path: Path, dict_path: Path) -> None:
    lines = yml_path.read_text(encoding="utf-8").splitlines()
    start = None
    for idx, line in enumerate(lines):
        if line.strip() == "character_dict:":
            start = idx + 1
            break
    if start is None:
        raise RuntimeError(f"character_dict not found in {yml_path}")
    chars = []
    i = start
    while i < len(lines):
        line = lines[i]
        if line.strip() == "":
            i += 1
            continue
        m = re.match(r"^(\s*)- ?(.*)$", line)
        if not m:
            break
        chars.append(unescape_yaml_scalar(m.group(2)))
        i += 1
    # One entry per line, encoded as space-separated Unicode code points so
    # whitespace/control characters cannot corrupt the line structure.
    encoded = "".join(" ".join(f"{ord(c):X}" for c in value) + "\n" for value in chars)
    dict_path.write_text(encoded, encoding="utf-8", newline="\n")
    print(f"wrote {dict_path.relative_to(ROOT)} ({len(chars)} entries)")


def fetch_ocr() -> None:
    d = MODELS / "ocr"
    for name, url in OCR_FILES.items():
        download(url, d / name, head_size(url))
    yml_to_dict(d / "rec_ch.yml", d / "rec_ch.dict.txt")
    yml_to_dict(d / "rec_ko.yml", d / "rec_ko.dict.txt")
    yml_to_dict(d / "rec_latin.yml", d / "rec_latin.dict.txt")


def fetch_langid() -> None:
    d = MODELS / "langid"
    download(LANGID_MODEL, d / "lid.176.ftz", head_size(LANGID_MODEL))


def fetch_nllb() -> None:
    d = MODELS / "nllb"
    d.mkdir(parents=True, exist_ok=True)
    zip_path = d / "nllb-200_600M_int8_ct2.zip"
    download(NLLB_ZIP, zip_path, head_size(NLLB_ZIP))
    with zipfile.ZipFile(zip_path) as zf:
        names = zf.namelist()
        base = names[0].split("/")[0] if names and "/" in names[0] else ""
        target = d / "model"
        marker = target / "model.bin"
        if not marker.exists():
            for info in zf.infolist():
                if info.is_dir():
                    continue
                rel = info.filename
                if base and rel.startswith(base + "/"):
                    rel = rel[len(base) + 1:]
                if not rel:
                    continue
                out = target / rel
                out.parent.mkdir(parents=True, exist_ok=True)
                with zf.open(info) as src, open(out, "wb") as dst:
                    dst.write(src.read())
            print(f"extracted {target.relative_to(ROOT)}")
        else:
            print("ok (cached) NLLB model")
    download(NLLB_SPM, d / "flores200_sacrebleu_tokenizer_spm.model", head_size(NLLB_SPM))


def fetch_hymt2() -> None:
    d = MODELS / "hymt2"
    download(HYMT2_GGUF, d / "Hy-MT2-1.8B-Q4_K_M.gguf", head_size(HYMT2_GGUF))


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("what", nargs="?", default="all", choices=["all", "ocr", "langid", "nllb", "hymt2"])
    args = ap.parse_args()
    if args.what in ("all", "ocr"):
        fetch_ocr()
    if args.what in ("all", "langid"):
        fetch_langid()
    if args.what in ("all", "nllb"):
        fetch_nllb()
    if args.what in ("all", "hymt2"):
        fetch_hymt2()


if __name__ == "__main__":
    main()

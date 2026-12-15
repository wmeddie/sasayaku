#!/usr/bin/env python3
"""Local OmniVoice TTS HTTP server for Sasayaku Guide (Yudo).

Endpoints:
  GET  /health  -> 200 {"ok": true, "device": ..., "loaded": bool, "presets": [...]}
  GET  /voices  -> 200 {"voices": [...], "default": ...}
  POST /synth   -> 200 audio/wav (24 kHz 16-bit mono PCM)
                   Body: {"text": "...", "voiceId": "default", "speed": 1.0, "language": null}

Also supports baking reusable voice presets via OmniVoice voice-design:
  python omnivoice_server.py --bake default --instruct "female, young adult, warm, clear, moderate pitch"
"""
from __future__ import annotations

import argparse
import io
import os
import threading
import time
import wave
from pathlib import Path
from typing import Optional

import numpy as np
import soundfile as sf
import torch
import uvicorn
from fastapi import FastAPI, HTTPException, Response
from pydantic import BaseModel, Field

# Avoid MIOpen/cuDNN conv hangs in OmniVoice's audio tokenizer on ROCm GPUs.
if getattr(torch.version, "hip", None):
    torch.backends.cudnn.enabled = False

SAMPLE_RATE = 24000
DEFAULT_MODEL = os.environ.get("OMNIVOICE_MODEL", "k2-fsa/OmniVoice")
DEFAULT_PRESETS_DIR = Path(
    os.environ.get(
        "OMNIVOICE_PRESETS_DIR",
        str(Path.home() / ".local" / "share" / "sasayaku" / "omnivoice" / "presets"),
    )
)
DEFAULT_VOICE = os.environ.get("OMNIVOICE_DEFAULT_VOICE", "default")
DEFAULT_REF_TEXT = (
    "Hello! I am Sasayaku, your local voice assistant. "
    "I can help navigate your desktop and explain anything on your screen clearly."
)
DEFAULT_INSTRUCT = "female, young adult, moderate pitch"

_LOCK = threading.Lock()
_MODEL = None
_DEVICE: Optional[str] = None
_DTYPE: Optional[torch.dtype] = None
_CLONE_PROMPTS: dict[str, object] = {}


def _select_device_and_dtype() -> tuple[str, torch.dtype]:
    requested = os.environ.get("OMNIVOICE_DEVICE", "auto").strip().lower()
    dtype_env = os.environ.get("OMNIVOICE_DTYPE", "auto").strip().lower()

    if requested == "auto":
        if torch.cuda.is_available():
            try:
                free_bytes, _total_bytes = torch.cuda.mem_get_info(0)
                free_gib = free_bytes / (1024 ** 3)
                if free_gib >= 2.2:
                    device = "cuda:0"
                else:
                    print(
                        f"[omnivoice] only {free_gib:.2f} GiB VRAM free; falling back to CPU",
                        flush=True,
                    )
                    device = "cpu"
            except Exception:
                device = "cuda:0"
        else:
            device = "cpu"
    else:
        device = requested

    if dtype_env == "bf16":
        dtype = torch.bfloat16
    elif dtype_env == "fp16":
        dtype = torch.float16
    elif dtype_env == "fp32":
        dtype = torch.float32
    else:
        if device.startswith("cuda"):
            # OmniVoice's audio vocoder needs float16's 10-bit mantissa;
            # bfloat16 causes occasional DC-offset/silent vocoder glitches.
            dtype = torch.float16
        else:
            dtype = torch.float32

    return device, dtype


def _get_model():
    global _MODEL, _DEVICE, _DTYPE
    if _MODEL is not None:
        return _MODEL

    with _LOCK:
        if _MODEL is not None:
            return _MODEL
        _DEVICE, _DTYPE = _select_device_and_dtype()
        t0 = time.time()
        print(
            f"[omnivoice] loading {DEFAULT_MODEL} on device={_DEVICE} dtype={_DTYPE}...",
            flush=True,
        )
        from omnivoice import OmniVoice

        _MODEL = OmniVoice.from_pretrained(
            DEFAULT_MODEL,
            device_map=_DEVICE,
            dtype=_DTYPE,
        )
        print(f"[omnivoice] model loaded in {time.time() - t0:.2f}s", flush=True)
        return _MODEL


def _detect_language(text: str) -> Optional[str]:
    for ch in text:
        o = ord(ch)
        if 0x3040 <= o <= 0x30FF or 0x4E00 <= o <= 0x9FFF or 0x3400 <= o <= 0x4DBF:
            return "Japanese"
    if any(c.isascii() and c.isalpha() for c in text):
        return "English"
    return None


def _language_name(language: Optional[str], text: str) -> Optional[str]:
    if not language:
        return _detect_language(text)
    low = language.strip().lower()
    if low in ("ja", "jp", "japanese"):
        return "Japanese"
    if low in ("en", "english"):
        return "English"
    if low in ("zh", "cn", "chinese"):
        return "Chinese"
    return language


def _list_presets(presets_dir: Path = DEFAULT_PRESETS_DIR) -> list[str]:
    if not presets_dir.exists():
        return []
    names = []
    for wav in sorted(presets_dir.glob("*.wav")):
        if wav.with_suffix(".txt").exists():
            names.append(wav.stem)
    return names


def _resolve_preset(voice_id: str, presets_dir: Path = DEFAULT_PRESETS_DIR) -> Optional[tuple[str, Path, str]]:
    clean = (voice_id or "").strip()
    if clean.startswith("preset:"):
        clean = clean[len("preset:") :]
    if clean.startswith("custom:"):
        clean = clean[len("custom:") :]

    candidates = []
    if clean:
        candidates.append(clean)
    if DEFAULT_VOICE and DEFAULT_VOICE not in candidates:
        candidates.append(DEFAULT_VOICE)
    for avail in _list_presets(presets_dir):
        if avail not in candidates:
            candidates.append(avail)

    for name in candidates:
        wav = presets_dir / f"{name}.wav"
        txt = presets_dir / f"{name}.txt"
        if wav.exists() and txt.exists():
            return name, wav, txt.read_text(encoding="utf-8").strip()
    return None


def bake_preset(
    preset_id: str,
    instruct: str = DEFAULT_INSTRUCT,
    ref_text: Optional[str] = None,
    presets_dir: Path = DEFAULT_PRESETS_DIR,
) -> Path:
    presets_dir.mkdir(parents=True, exist_ok=True)
    txt_path = presets_dir / f"{preset_id}.txt"
    wav_path = presets_dir / f"{preset_id}.wav"

    if ref_text is None:
        if txt_path.exists():
            ref_text = txt_path.read_text(encoding="utf-8").strip()
        else:
            ref_text = DEFAULT_REF_TEXT
            txt_path.write_text(ref_text + "\n", encoding="utf-8")
    else:
        txt_path.write_text(ref_text.strip() + "\n", encoding="utf-8")

    model = _get_model()
    with _LOCK:
        t0 = time.time()
        audio = model.generate(
            text=ref_text,
            language=_detect_language(ref_text),
            instruct=instruct,
        )
    samples = np.asarray(audio[0], dtype=np.float32).squeeze()
    sf.write(str(wav_path), samples, SAMPLE_RATE, subtype="PCM_16")
    _CLONE_PROMPTS.pop(preset_id, None)
    print(
        f"[omnivoice] baked preset '{preset_id}' -> {wav_path} "
        f"({len(samples) / SAMPLE_RATE:.2f}s audio in {time.time() - t0:.2f}s)",
        flush=True,
    )
    return wav_path


def _get_clone_prompt(voice_id: str):
    resolved = _resolve_preset(voice_id)
    if resolved is None:
        bake_preset(DEFAULT_VOICE)
        resolved = _resolve_preset(DEFAULT_VOICE)
    if resolved is None:
        return None
    name, wav_path, ref_text = resolved
    prompt = _CLONE_PROMPTS.get(name)
    if prompt is None:
        model = _get_model()
        prompt = model.create_voice_clone_prompt(str(wav_path), ref_text=ref_text)
        _CLONE_PROMPTS[name] = prompt
        print(f"[omnivoice] cached clone prompt for preset '{name}'", flush=True)
    return prompt


def _pcm16_wav_bytes(samples: np.ndarray) -> bytes:
    mono = np.asarray(samples, dtype=np.float32).squeeze()
    pcm = (np.clip(mono, -1.0, 1.0) * 32767.0).astype(np.int16)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SAMPLE_RATE)
        w.writeframes(pcm.tobytes())
    return buf.getvalue()


class SynthRequest(BaseModel):
    text: str = Field(min_length=1, max_length=4000)
    voiceId: str = Field(default=DEFAULT_VOICE)
    speed: float = Field(default=1.0, ge=0.7, le=1.4)
    language: Optional[str] = None
    instruct: Optional[str] = None


app = FastAPI(title="Sasayaku Local OmniVoice TTS")


@app.on_event("startup")
def _on_startup() -> None:
    if os.environ.get("OMNIVOICE_EAGER_LOAD", "1") == "1":
        model = _get_model()
        prompt = _get_clone_prompt(DEFAULT_VOICE)
        if prompt is not None:
            with _LOCK:
                t0 = time.time()
                _ = model.generate(text="Ready.", language="English", voice_clone_prompt=prompt, speed=1.0)
                if torch.cuda.is_available():
                    torch.cuda.empty_cache()
                print(f"[omnivoice] warmup finished in {time.time() - t0:.2f}s", flush=True)


@app.get("/health")
def health() -> dict:
    return {
        "ok": True,
        "model": DEFAULT_MODEL,
        "device": _DEVICE or "unloaded",
        "dtype": str(_DTYPE) if _DTYPE else "unloaded",
        "loaded": _MODEL is not None,
        "default_voice": DEFAULT_VOICE,
        "presets": _list_presets(),
    }


@app.get("/voices")
def voices() -> dict:
    return {
        "default": DEFAULT_VOICE,
        "presets_dir": str(DEFAULT_PRESETS_DIR),
        "voices": _list_presets(),
    }


@app.post("/synth")
def synth(req: SynthRequest) -> Response:
    text = req.text.strip()
    if not text:
        raise HTTPException(status_code=400, detail="text must not be empty")

    model = _get_model()
    lang = _language_name(req.language, text)
    speed = float(max(0.8, min(1.2, req.speed)))

    t0 = time.time()
    with _LOCK:
        if req.instruct:
            audio = model.generate(
                text=text,
                language=lang,
                instruct=req.instruct,
                speed=speed,
            )
        else:
            prompt = _get_clone_prompt(req.voiceId)
            audio = model.generate(
                text=text,
                language=lang,
                voice_clone_prompt=prompt,
                speed=speed,
            )

    samples = np.asarray(audio[0], dtype=np.float32).squeeze()
    if torch.cuda.is_available():
        torch.cuda.empty_cache()
    wav_bytes = _pcm16_wav_bytes(samples)
    elapsed = time.time() - t0
    dur = len(samples) / SAMPLE_RATE
    print(
        f"[omnivoice] synth ({elapsed:.2f}s for {dur:.2f}s audio, rtf={elapsed / max(dur, 0.01):.2f}, "
        f"voice={req.voiceId}, lang={lang}): {text[:80]!r}",
        flush=True,
    )
    return Response(content=wav_bytes, media_type="audio/wav")


def main() -> None:
    ap = argparse.ArgumentParser(description="Local OmniVoice TTS server")
    ap.add_argument("--host", default=os.environ.get("OMNIVOICE_HOST", "127.0.0.1"))
    ap.add_argument("--port", type=int, default=int(os.environ.get("OMNIVOICE_PORT", "8091")))
    ap.add_argument("--bake", metavar="PRESET_ID", help="Bake a preset .wav and exit")
    ap.add_argument("--instruct", default=DEFAULT_INSTRUCT, help="Voice-design instruct tags for --bake")
    ap.add_argument("--ref-text", default=None, help="Reference text for --bake")
    args = ap.parse_args()

    if args.bake:
        bake_preset(args.bake, instruct=args.instruct, ref_text=args.ref_text)
        return

    uvicorn.run(app, host=args.host, port=args.port, log_level="info")


if __name__ == "__main__":
    main()

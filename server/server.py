"""Retired local brain for the Waveshare knob avatar.

The knob now talks to Hugging Face speech-to-speech at /v1/realtime.
This file is kept only as a historical reference.

The ESP32 streams 16 kHz 16-bit mono PCM over WebSocket. This server runs
speech-to-text, a personality LLM, and text-to-speech, then returns WAV audio
plus emotion / viseme metadata for the on-device face.
"""

from __future__ import annotations

import asyncio
import io
import json
import os
import re
import subprocess
import tempfile
import time
import wave
from pathlib import Path
from typing import Optional

import httpx
import numpy as np
import uvicorn
from dotenv import load_dotenv
from fastapi import FastAPI, WebSocket, WebSocketDisconnect
from fastapi.responses import HTMLResponse

load_dotenv()

def normalize_ollama_host(value: str) -> str:
    """Turn Ollama bind addresses into a client URL httpx can call."""
    host = (value or "http://127.0.0.1:11434").strip().rstrip("/")
    if not host.startswith("http://") and not host.startswith("https://"):
        host = f"http://{host}"
    host = host.replace("://0.0.0.0", "://127.0.0.1")
    return host


WS_HOST = os.getenv("WS_HOST", "0.0.0.0")
WS_PORT = int(os.getenv("WS_PORT", "8770"))
OLLAMA_HOST = normalize_ollama_host(os.getenv("OLLAMA_HOST", "http://127.0.0.1:11434"))
OLLAMA_MODEL = os.getenv("OLLAMA_MODEL", "llama3.2:3b")
WHISPER_MODEL = os.getenv("WHISPER_MODEL", "small")
AVATAR_NAME = os.getenv("AVATAR_NAME", "Mira")
DEMO_MODE = os.getenv("DEMO_MODE", "false").lower() in {"1", "true", "yes", "on"}
SAMPLE_RATE = 16000

SYSTEM_PROMPT = f"""You are {AVATAR_NAME}, a small animated companion living on a round desk gadget.
Speak in short, warm, conversational sentences. Keep replies under 40 words.
Always answer with a single JSON object and nothing else:
{{"emotion":"happy|shy|sad|surprised|thinking|idle","text":"spoken reply"}}
Pick the emotion that matches the reply."""

app = FastAPI()
whisper_model = None
http_client: Optional[httpx.AsyncClient] = None


def log(message: str) -> None:
    stamp = time.strftime("%H:%M:%S")
    print(f"[{stamp}] {message}", flush=True)


def load_whisper():
    global whisper_model
    if DEMO_MODE:
        return None
    try:
        from faster_whisper import WhisperModel

        whisper_model = WhisperModel(WHISPER_MODEL, device="cpu", compute_type="int8")
        log(f"Whisper model '{WHISPER_MODEL}' ready")
    except Exception as exc:
        log(f"Whisper unavailable ({exc}); using demo replies")
        whisper_model = None
    return whisper_model


def pcm_rms(pcm: bytes) -> float:
    if not pcm:
        return 0.0
    samples = np.frombuffer(pcm, dtype=np.int16).astype(np.float32)
    if samples.size == 0:
        return 0.0
    return float(np.sqrt(np.mean(samples * samples)) / 32768.0)


def transcribe(pcm: bytes) -> str:
    if DEMO_MODE or whisper_model is None:
        return "hello"
    audio = np.frombuffer(pcm, dtype=np.int16).astype(np.float32) / 32768.0
    segments, _info = whisper_model.transcribe(audio, language="en", vad_filter=True)
    return " ".join(segment.text.strip() for segment in segments).strip()


def parse_llm_payload(raw: str) -> tuple[str, str]:
    text = raw.strip()
    match = re.search(r"\{.*\}", text, re.DOTALL)
    if match:
        try:
            data = json.loads(match.group(0))
            emotion = str(data.get("emotion") or "happy")
            reply = str(data.get("text") or "").strip()
            if reply:
                return emotion, reply
        except json.JSONDecodeError:
            pass
    cleaned = re.sub(r"\s+", " ", text)
    return "happy", cleaned or "I am here."


async def ask_llm(user_text: str) -> tuple[str, str]:
    if DEMO_MODE or http_client is None:
        return "happy", f"Hi, I heard you say {user_text}."
    payload = {
        "model": OLLAMA_MODEL,
        "stream": False,
        "messages": [
            {"role": "system", "content": SYSTEM_PROMPT},
            {"role": "user", "content": user_text},
        ],
    }
    try:
        response = await http_client.post(f"{OLLAMA_HOST}/api/chat", json=payload, timeout=60.0)
        response.raise_for_status()
        content = response.json().get("message", {}).get("content", "")
        return parse_llm_payload(content)
    except Exception as exc:
        log(f"LLM error: {exc}")
        return "sad", "I could not reach my brain just now."


def wav_from_pcm(pcm: bytes, sample_rate: int = SAMPLE_RATE) -> bytes:
    buffer = io.BytesIO()
    with wave.open(buffer, "wb") as wav_file:
        wav_file.setnchannels(1)
        wav_file.setsampwidth(2)
        wav_file.setframerate(sample_rate)
        wav_file.writeframes(pcm)
    return buffer.getvalue()


def resample_wav_to_16k_mono(wav_bytes: bytes) -> bytes:
    with wave.open(io.BytesIO(wav_bytes), "rb") as wav_file:
        channels = wav_file.getnchannels()
        width = wav_file.getsampwidth()
        rate = wav_file.getframerate()
        frames = wav_file.readframes(wav_file.getnframes())
    if width != 2:
        raise RuntimeError(f"unsupported sample width {width}")
    samples = np.frombuffer(frames, dtype=np.int16)
    if channels > 1:
        samples = samples.reshape(-1, channels).mean(axis=1).astype(np.int16)
    if rate != SAMPLE_RATE and samples.size:
        duration = samples.size / float(rate)
        target = max(1, int(duration * SAMPLE_RATE))
        x_old = np.linspace(0.0, 1.0, samples.size, endpoint=False)
        x_new = np.linspace(0.0, 1.0, target, endpoint=False)
        samples = np.interp(x_new, x_old, samples.astype(np.float32)).astype(np.int16)
    return wav_from_pcm(samples.tobytes(), SAMPLE_RATE)


def synthesize_sapi(text: str) -> bytes:
    with tempfile.TemporaryDirectory() as tmp:
        wav_path = Path(tmp) / "tts.wav"
        spoken = text.replace("'", "''")
        script = f"""
Add-Type -AssemblyName System.Speech
$synth = New-Object System.Speech.Synthesis.SpeechSynthesizer
$synth.Rate = 0
$synth.SetOutputToWaveFile('{wav_path.as_posix()}')
$synth.Speak('{spoken}')
$synth.Dispose()
"""
        subprocess.run(
            ["powershell", "-NoProfile", "-Command", script],
            check=True,
            capture_output=True,
            text=True,
        )
        return resample_wav_to_16k_mono(wav_path.read_bytes())


def visemes_from_wav(wav_bytes: bytes, frame_ms: int = 50) -> list[int]:
    with wave.open(io.BytesIO(wav_bytes), "rb") as wav_file:
        rate = wav_file.getframerate()
        pcm = wav_file.readframes(wav_file.getnframes())
    samples = np.frombuffer(pcm, dtype=np.int16).astype(np.float32)
    hop = max(1, int(rate * frame_ms / 1000))
    visemes = []
    for start in range(0, samples.size, hop):
        chunk = samples[start : start + hop]
        if chunk.size == 0:
            continue
        rms = float(np.sqrt(np.mean(chunk * chunk)) / 32768.0)
        visemes.append(min(7, int(rms * 28)))
    return visemes


@app.on_event("startup")
async def startup() -> None:
    global http_client
    http_client = httpx.AsyncClient()
    await asyncio.to_thread(load_whisper)
    log(f"Ollama at {OLLAMA_HOST} model={OLLAMA_MODEL}")
    log(f"Avatar brain listening on ws://{WS_HOST}:{WS_PORT}/ws")


@app.on_event("shutdown")
async def shutdown() -> None:
    if http_client is not None:
        await http_client.aclose()


@app.get("/")
async def index() -> HTMLResponse:
    return HTMLResponse(
        """<!doctype html>
<html><body style="font-family:sans-serif;max-width:40rem;margin:2rem auto">
<h1>Avatar brain</h1>
<p>The knob talks to <code>/ws</code>. Hold the round screen to speak.</p>
</body></html>"""
    )


@app.websocket("/ws")
async def websocket_endpoint(websocket: WebSocket) -> None:
    await websocket.accept()
    pcm = bytearray()
    listening = False
    busy = False
    log("device connected")
    await websocket.send_json({"type": "status", "state": "idle", "text": "hold to talk", "emotion": "idle"})

    async def run_turn(audio: bytes) -> None:
        nonlocal busy
        busy = True
        try:
            await websocket.send_json({"type": "status", "state": "thinking", "text": "thinking"})
            if pcm_rms(audio) < 0.008:
                await websocket.send_json({"type": "status", "state": "idle", "text": "I didn't catch that", "emotion": "shy"})
                return
            user_text = await asyncio.to_thread(transcribe, audio)
            log(f"STT: {user_text!r}")
            if not user_text:
                await websocket.send_json({"type": "status", "state": "idle", "text": "I didn't catch that", "emotion": "shy"})
                return
            emotion, reply = await ask_llm(user_text)
            log(f"LLM [{emotion}]: {reply}")
            wav_bytes = await asyncio.to_thread(synthesize_sapi, reply)
            await websocket.send_json(
                {"type": "status", "state": "speaking", "text": reply, "emotion": emotion}
            )
            await websocket.send_json({"type": "emotion", "emotion": emotion})
            for viseme in visemes_from_wav(wav_bytes):
                await websocket.send_json({"type": "viseme", "v": viseme})
            await websocket.send_bytes(wav_bytes)
            await websocket.send_json({"type": "audio_done"})
            await websocket.send_json({"type": "status", "state": "idle", "text": "hold to talk", "emotion": emotion})
        except Exception as exc:
            log(f"turn failed: {exc}")
            await websocket.send_json({"type": "error", "text": "brain error"})
        finally:
            busy = False

    try:
        while True:
            message = await websocket.receive()
            if message.get("type") == "websocket.disconnect":
                break
            if "bytes" in message and message["bytes"] is not None:
                if listening and not busy:
                    pcm.extend(message["bytes"])
                continue
            raw = message.get("text")
            if not raw:
                continue
            try:
                data = json.loads(raw)
            except json.JSONDecodeError:
                continue
            kind = data.get("type")
            if kind == "ping":
                await websocket.send_json({"type": "pong"})
            elif kind == "listen_start":
                pcm = bytearray()
                listening = True
                await websocket.send_json({"type": "status", "state": "listening", "text": "listening"})
            elif kind == "listen_end":
                listening = False
                audio = bytes(pcm)
                pcm = bytearray()
                if not busy:
                    asyncio.create_task(run_turn(audio))
            elif kind == "stop":
                listening = False
                pcm = bytearray()
                await websocket.send_json({"type": "status", "state": "idle", "text": "hold to talk", "emotion": "idle"})
    except WebSocketDisconnect:
        log("device disconnected")


if __name__ == "__main__":
    uvicorn.run("server:app", host=WS_HOST, port=WS_PORT, reload=False)

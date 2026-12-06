#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Standalone Local TTS Service for Ellen Desktop Pet.
Exposes:
  GET  /health -> JSON status, backend, emotions, and available voices
  POST /tts    -> Synthesizes Chinese text to RIFF/WAVE audio (audio/wav)
  --stdio      -> Persistent JSONL stdio worker managed by chat_bridge.py

Supported backends:
  1. "gpt_sovits" (optional, for Ellen):
     Fine-tuned GPT-SoVITS v2 (FP16 CUDA) with 5-bucket emotion routing
     (calm / lazy / happy / tsundere / serious). Runs either in-process
     (configured via ELLEN_GPT_SOVITS_ROOT / --gpt-sovits-root or tts.json)
     or via external api_v2.py (127.0.0.1:9880).
  2. "onecore" (fallback):
     Persistent Windows OneCore SpeechSynthesizer worker (original pitch=1.0, Chinese SSML).
"""

import argparse
import base64
import ctypes
import io
import json
import os
import re
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from xml.sax.saxutils import escape as xml_escape

def _env_path(name: str) -> Path | None:
    raw = os.environ.get(name, "").strip()
    return Path(raw) if raw else None


DEFAULT_GPT_SOVITS_ROOT: Path | None = _env_path("ELLEN_GPT_SOVITS_ROOT")
DEFAULT_GPT_SOVITS_CONFIG: Path | None = _env_path("ELLEN_GPT_SOVITS_CONFIG") or (
    DEFAULT_GPT_SOVITS_ROOT / "GPT_SoVITS" / "configs" / "ellen_tts_infer.yaml"
    if DEFAULT_GPT_SOVITS_ROOT is not None
    else None
)
DEFAULT_EMOTION_REFS_JSON: Path | None = _env_path("ELLEN_EMOTION_REFS_JSON")


def _has_default_gpt_sovits_config() -> bool:
    return DEFAULT_GPT_SOVITS_CONFIG is not None and DEFAULT_GPT_SOVITS_CONFIG.is_file()


def _has_gpt_sovits_payload(payload: dict) -> bool:
    return any(
        bool(str(payload.get(key) or "").strip())
        for key in ("gptSovitsRoot", "gptSovitsConfig", "emotionRefsPath", "refAudioPath", "gptSovitsUrl")
    )


def _resolve_backend(payload: dict) -> str:
    explicit = str(payload.get("backend") or "").strip().lower()
    if explicit:
        return explicit
    if _has_default_gpt_sovits_config() or _has_gpt_sovits_payload(payload):
        return "gpt_sovits"
    return "onecore"


def _apply_gpt_sovits_payload_paths(payload: dict) -> None:
    if payload.get("gptSovitsRoot"):
        GSV_WORKER.root = Path(str(payload["gptSovitsRoot"]))
    if payload.get("gptSovitsConfig"):
        GSV_WORKER.config_path = Path(str(payload["gptSovitsConfig"]))

POWERSHELL_WORKER_SCRIPT = r"""
[Console]::InputEncoding = [System.Text.Encoding]::UTF8
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Runtime.WindowsRuntime
$null = [Windows.Media.SpeechSynthesis.SpeechSynthesizer, Windows.Media.SpeechSynthesis, ContentType = WindowsRuntime]
$null = [Windows.Storage.Streams.DataReader, Windows.Storage.Streams, ContentType = WindowsRuntime]
$null = [Windows.Foundation.IAsyncOperation`1, Windows.Foundation, ContentType = WindowsRuntime]

$asTaskGeneric = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
})[0]

function Await-WinRt($WinRtTask, $ResultType) {
    $asTask = $asTaskGeneric.MakeGenericMethod($ResultType)
    $netTask = $asTask.Invoke($null, @($WinRtTask))
    $netTask.Wait(-1) | Out-Null
    return $netTask.Result
}

$synth = New-Object Windows.Media.SpeechSynthesis.SpeechSynthesizer
$allVoices = [Windows.Media.SpeechSynthesis.SpeechSynthesizer]::AllVoices
$zhVoices = @($allVoices | Where-Object { $_.Language -like 'zh*' })

$initInfo = @{
    ok = $true
    voices = @($zhVoices | ForEach-Object { $_.DisplayName })
} | ConvertTo-Json -Compress
[Console]::Out.WriteLine("READY:" + $initInfo)
[Console]::Out.Flush()

while ($null -ne ($line = [Console]::In.ReadLine())) {
    if ([string]::IsNullOrWhiteSpace($line)) { continue }
    try {
        $req = $line | ConvertFrom-Json
        $voiceQuery = [string]$req.voice
        $selected = $null
        if (-not [string]::IsNullOrWhiteSpace($voiceQuery)) {
            $selected = $zhVoices | Where-Object { $_.DisplayName -match [Regex]::Escape($voiceQuery) } | Select-Object -First 1
        }
        if ($null -eq $selected -and $zhVoices.Count -gt 0) {
            $selected = $zhVoices[0]
        }
        if ($null -ne $selected) {
            $synth.Voice = $selected
        }

        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        if ($req.isSsml) {
            $stream = Await-WinRt ($synth.SynthesizeSsmlToStreamAsync([string]$req.content)) ([Windows.Media.SpeechSynthesis.SpeechSynthesisStream])
        } else {
            $stream = Await-WinRt ($synth.SynthesizeTextToStreamAsync([string]$req.content)) ([Windows.Media.SpeechSynthesis.SpeechSynthesisStream])
        }
        $sw.Stop()

        $size = [uint32]$stream.Size
        $reader = New-Object Windows.Storage.Streams.DataReader($stream.GetInputStreamAt(0))
        $null = Await-WinRt ($reader.LoadAsync($size)) ([uint32])
        $bytes = New-Object byte[]($size)
        $reader.ReadBytes($bytes)
        $reader.Dispose()
        $stream.Dispose()

        $resp = @{
            ok = $true
            voice = $synth.Voice.DisplayName
            ms = $sw.ElapsedMilliseconds
            wavBase64 = [Convert]::ToBase64String($bytes)
        } | ConvertTo-Json -Compress
        [Console]::Out.WriteLine($resp)
        [Console]::Out.Flush()
    } catch {
        $errResp = @{
            ok = $false
            error = $_.Exception.Message
        } | ConvertTo-Json -Compress
        [Console]::Out.WriteLine($errResp)
        [Console]::Out.Flush()
    }
}
"""

ZHE5_PATTERN = re.compile(
    r"(?<![睡找猜点打执附沉衣])([\u4e00-\u9fff])着"
    r"(?!急|慌|迷|魔|火|凉|相|落|手|眼|重|力|实|想|意|陆|装)"
)
LEADING_EN_PATTERN = re.compile(r"(^|[，。！？；：、\s])嗯(?=[，。！？；：、…\s]|$)")
ELLIPSIS_PATTERN = re.compile(r"(?:…+|\.{2,})")
STAGE_DIRECTION_PATTERN = re.compile(r"(\([^)\n]{1,30}\)|（[^）\n]{1,30}）|\*[^*\n]{1,30}\*)")
EMOTION_TAG_PATTERN = re.compile(r"^\s*\[([a-zA-Z_\u4e00-\u9fff]+)\]\s*")

EMOTION_ALIASES = {
    "calm": "calm",
    "normal": "calm",
    "neutral": "calm",
    "平静": "calm",
    "日常": "calm",
    "lazy": "lazy",
    "sleepy": "lazy",
    "tired": "lazy",
    "慵懒": "lazy",
    "犯困": "lazy",
    "happy": "happy",
    "joy": "happy",
    "sweet": "happy",
    "开心": "happy",
    "愉快": "happy",
    "tsundere": "tsundere",
    "annoyed": "tsundere",
    "complain": "tsundere",
    "傲娇": "tsundere",
    "吐槽": "tsundere",
    "嫌麻烦": "tsundere",
    "serious": "serious",
    "work": "serious",
    "reliable": "serious",
    "认真": "serious",
    "严肃": "serious",
}

EMOTION_KEYWORDS = [
    ("lazy", ("困", "睡觉", "想睡", "哈欠", "好累", "摸鱼", "午休", "趴一会", "休息一会", "惬意")),
    ("happy", ("太好了", "好吃", "棒棒糖", "冰淇淋", "甜食", "赢了", "好运", "开心", "喜欢")),
    ("tsundere", ("哼", "才没有", "才不是", "笨蛋", "啰嗦", "别误会", "好麻烦", "真麻烦", "震惊什么", "呃…")),
    ("serious", ("清除", "委托", "危险", "战斗", "交给我", "注意安全", "小心", "障碍", "立刻")),
]


def extract_emotion_and_clean_text(raw_text: str, explicit_emotion: str = "") -> tuple[str, str]:
    text = raw_text or ""
    detected = (explicit_emotion or "").strip().lower()
    m = EMOTION_TAG_PATTERN.match(text)
    if m:
        tag = m.group(1).strip().lower()
        text = text[m.end():]
        if not detected:
            detected = tag
    # Strip any additional inline [tag] markers at start
    text = EMOTION_TAG_PATTERN.sub("", text)
    clean = normalize_spoken_text(text)

    emotion = EMOTION_ALIASES.get(detected, "")
    if not emotion:
        for emo_key, keywords in EMOTION_KEYWORDS:
            if any(kw in clean for kw in keywords):
                emotion = emo_key
                break
    if not emotion:
        emotion = "calm"
    return emotion, clean


def normalize_spoken_text(raw_text: str) -> str:
    text = STAGE_DIRECTION_PATTERN.sub("", raw_text or "")
    text = EMOTION_TAG_PATTERN.sub("", text)
    text = text.replace("\r", " ").replace("\n", " ").strip()
    text = re.sub(r"\s+", " ", text)
    return text


def load_emotion_refs(refs_path: str = "") -> dict:
    path = Path(refs_path) if refs_path else DEFAULT_EMOTION_REFS_JSON
    if path is not None and path.is_file():
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                if isinstance(data.get("emotions"), dict):
                    return data["emotions"]
                return {k: v for k, v in data.items() if isinstance(v, dict)}
        except Exception:
            pass
    return {}


def resolve_emotion_reference(emotion: str, payload: dict) -> tuple[str, str, str]:
    refs = load_emotion_refs(payload.get("emotionRefsPath", ""))
    emo = emotion if emotion in refs else ("calm" if "calm" in refs else "")
    if emo and emo in refs:
        entry = refs[emo]
        wav_path = entry.get("wav_path") or entry.get("wav") or ""
        prompt_text = entry.get("prompt_text") or entry.get("text") or ""
        prompt_lang = entry.get("prompt_lang") or entry.get("lang") or "zh"
        if wav_path and os.path.isfile(wav_path):
            return wav_path, prompt_text, prompt_lang

    ref_audio = payload.get("refAudioPath") or ""
    prompt_text = payload.get("promptText") or ""
    prompt_lang = payload.get("promptLang") or "zh"
    return ref_audio, prompt_text, prompt_lang


def build_onecore_ssml(text: str, voice_name: str, rate: float = 0.96) -> str:
    _, clean = extract_emotion_and_clean_text(text)
    if not clean:
        raise ValueError("Text is empty after normalization.")

    clean = ELLIPSIS_PATTERN.sub("[[BREAK_160]]", clean)
    clean = LEADING_EN_PATTERN.sub(r"\1[[PH_EN4]]", clean)
    clean = ZHE5_PATTERN.sub(r"\1[[PH_ZHE5]]", clean)

    escaped = xml_escape(clean)
    escaped = escaped.replace("[[BREAK_160]]", '<break time="160ms"/>')
    escaped = escaped.replace("[[PH_EN4]]", '<phoneme alphabet="sapi" ph="en 4">嗯</phoneme>')
    escaped = escaped.replace("[[PH_ZHE5]]", '<phoneme alphabet="sapi" ph="zhe 5">着</phoneme>')

    clamped_rate = max(0.75, min(1.25, float(rate)))
    voice_attr = f' name="{xml_escape(voice_name)}"' if voice_name else ""
    return (
        '<speak version="1.0" xmlns="http://www.w3.org/2001/10/synthesis" xml:lang="zh-CN">'
        f"<voice{voice_attr}>"
        f'<prosody rate="{clamped_rate:.2f}" pitch="default">'
        f"{escaped}"
        "</prosody>"
        "</voice>"
        "</speak>"
    )


class OneCoreWorker:
    def __init__(self):
        self._lock = threading.Lock()
        self._proc = None
        self.voices = []

    def ensure_started(self):
        if self._proc is not None and self._proc.poll() is None:
            return
        encoded = base64.b64encode(POWERSHELL_WORKER_SCRIPT.encode("utf-16le")).decode("ascii")
        creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000)
        self._proc = subprocess.Popen(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            creationflags=creationflags,
        )
        deadline = time.time() + 15.0
        while time.time() < deadline:
            line = self._proc.stdout.readline()
            if not line:
                err = self._proc.stderr.read() if self._proc.stderr else ""
                raise RuntimeError(f"OneCore PowerShell worker exited early: {err}")
            line = line.strip()
            if line.startswith("READY:"):
                info = json.loads(line[len("READY:"):])
                self.voices = info.get("voices", [])
                return
        raise TimeoutError("Timed out waiting for OneCore PowerShell worker to initialize.")

    def resolve_voice_display_name(self, query: str) -> str:
        if not self.voices:
            return ""
        if query:
            q_lower = query.lower()
            for v in self.voices:
                if q_lower in v.lower():
                    return v
        return self.voices[0]

    def synthesize(self, text: str, voice: str = "Huihui", rate: float = 0.96) -> tuple[bytes, str, int]:
        with self._lock:
            self.ensure_started()
            resolved_voice = self.resolve_voice_display_name(voice)
            ssml = build_onecore_ssml(text, resolved_voice, rate)
            payload = json.dumps(
                {"voice": resolved_voice, "isSsml": True, "content": ssml},
                ensure_ascii=False,
            )
            self._proc.stdin.write(payload + "\n")
            self._proc.stdin.flush()

            while True:
                line = self._proc.stdout.readline()
                if not line:
                    raise RuntimeError("OneCore worker closed stdout unexpectedly.")
                line = line.strip()
                if not line.startswith("{"):
                    continue
                resp = json.loads(line)
                if not resp.get("ok"):
                    raise RuntimeError(resp.get("error", "Unknown OneCore synthesis error"))
                wav_bytes = base64.b64decode(resp["wavBase64"])
                return wav_bytes, resp.get("voice", resolved_voice), int(resp.get("ms", 0))


class InProcessGptSovitsWorker:
    def __init__(self, gpt_sovits_root: Path | None = None, config_path: Path | None = None):
        self._lock = threading.Lock()
        self.root = gpt_sovits_root if gpt_sovits_root is not None else DEFAULT_GPT_SOVITS_ROOT
        self.config_path = config_path if config_path is not None else DEFAULT_GPT_SOVITS_CONFIG
        self._pipeline = None
        self._warmed = False

    def ensure_loaded(self):
        if self._pipeline is not None:
            return
        root = self.root if self.root is not None else DEFAULT_GPT_SOVITS_ROOT
        config_path = self.config_path if self.config_path is not None else DEFAULT_GPT_SOVITS_CONFIG
        if root is None or not root.is_dir():
            raise FileNotFoundError(f"GPT-SoVITS root directory not configured or not found: {root}")
        self.root = root
        cfg_file = config_path if (config_path is not None and config_path.is_file()) else (self.root / "GPT_SoVITS" / "configs" / "tts_infer.yaml")
        if not cfg_file.is_file():
            raise FileNotFoundError(f"GPT-SoVITS config not found: {cfg_file}")

        root_str = str(self.root)
        sub_str = str(self.root / "GPT_SoVITS")
        if root_str not in sys.path:
            sys.path.insert(0, root_str)
        if sub_str not in sys.path:
            sys.path.insert(0, sub_str)

        prev_cwd = os.getcwd()
        try:
            os.chdir(root_str)
            numba_cache = self.root / "TEMP" / "numba_cache"
            numba_cache.mkdir(parents=True, exist_ok=True)
            os.environ.setdefault("NUMBA_CACHE_DIR", str(numba_cache))
            # Redirect stdout to stderr while importing/loading GPT-SoVITS so --stdio protocol stays clean
            real_stdout = sys.stdout
            sys.stdout = sys.stderr
            try:
                from GPT_SoVITS.TTS_infer_pack.TTS import TTS, TTS_Config
                tts_cfg = TTS_Config(str(cfg_file))
                self._pipeline = TTS(tts_cfg)
            finally:
                sys.stdout = real_stdout
        finally:
            os.chdir(prev_cwd)

    def _run_pipeline_infer(self, clean_text: str, ref_audio: str, prompt_text: str, prompt_lang: str = "zh", speed_factor: float = 1.0):
        prev_cwd = os.getcwd()
        real_stdout = sys.stdout
        try:
            os.chdir(str(self.root))
            sys.stdout = sys.stderr
            import numpy as np
            req = {
                "text": clean_text,
                "text_lang": "zh",
                "ref_audio_path": ref_audio,
                "aux_ref_audio_paths": [],
                "prompt_text": prompt_text,
                "prompt_lang": prompt_lang or "zh",
                "top_k": 15,
                "top_p": 1.0,
                "temperature": 0.85,
                "text_split_method": "cut5",
                "batch_size": 1,
                "batch_threshold": 0.75,
                "split_bucket": True,
                "speed_factor": max(0.75, min(1.35, float(speed_factor or 1.0))),
                "fragment_interval": 0.22,
                "seed": -1,
                "parallel_infer": True,
                "use_cuda_graph": True,
                "use_flash_attention": True,
                "repetition_penalty": 1.35,
                "streaming_mode": False,
                "return_fragment": False,
            }
            if getattr(self._pipeline.configs, "version", "") == "v5turbo":
                req["sample_steps"] = 4
            sr = 32000
            chunks = []
            for chunk_sr, chunk_audio in self._pipeline.run(req):
                sr = int(chunk_sr)
                chunks.append(chunk_audio)
            if not chunks:
                raise RuntimeError("GPT-SoVITS generated empty audio.")
            full_audio = np.concatenate(chunks, axis=0) if len(chunks) > 1 else chunks[0]
            self._warmed = True
            return sr, full_audio
        finally:
            sys.stdout = real_stdout
            os.chdir(prev_cwd)

    def prewarm(self, ref_audio: str, prompt_text: str, prompt_lang: str = "zh") -> tuple[bool, int]:
        """Load weights if needed and run one silent forward pass so CUDA/Numba JIT caches are warm."""
        with self._lock:
            self.ensure_loaded()
            if self._warmed:
                return True, 0
            t0 = time.perf_counter()
            self._run_pipeline_infer("你好。", ref_audio, prompt_text, prompt_lang, 1.0)
            return False, int((time.perf_counter() - t0) * 1000)

    def synthesize(self, clean_text: str, ref_audio: str, prompt_text: str, prompt_lang: str = "zh", speed_factor: float = 1.0) -> tuple[bytes, int]:
        with self._lock:
            self.ensure_loaded()
            t0 = time.perf_counter()
            import numpy as np
            sr, full_audio = self._run_pipeline_infer(clean_text, ref_audio, prompt_text, prompt_lang, speed_factor)
            if full_audio.dtype != np.int16:
                full_audio = np.clip(full_audio * 32768.0, -32768, 32767).astype(np.int16)

            buf = io.BytesIO()
            with wave.open(buf, "wb") as wf:
                wf.setnchannels(1)
                wf.setsampwidth(2)
                wf.setframerate(sr)
                wf.writeframes(full_audio.tobytes())
            wav_bytes = buf.getvalue()
            ms = int((time.perf_counter() - t0) * 1000)
            return wav_bytes, ms


ONECORE_WORKER = OneCoreWorker()
GSV_WORKER = InProcessGptSovitsWorker()


def synthesize_gpt_sovits(payload: dict) -> tuple[bytes, str, int, str, str]:
    emotion, clean_text = extract_emotion_and_clean_text(
        payload.get("text", ""),
        explicit_emotion=str(payload.get("emotion", "")),
    )
    if not clean_text:
        raise ValueError("Text is empty after normalization.")

    ref_audio, prompt_text, prompt_lang = resolve_emotion_reference(emotion, payload)
    if not ref_audio or not os.path.isfile(ref_audio):
        raise FileNotFoundError(f"GPT-SoVITS reference audio not found for emotion '{emotion}': {ref_audio}")

    speed = float(payload.get("rate", 1.0) or 1.0)
    # If rate was set to 0.96 default for OneCore, normalize to 1.0 for natural Ellen speed
    if abs(speed - 0.96) < 0.015:
        speed = 1.0

    # Prefer in-process fine-tuned GPT-SoVITS v2 if available in current Python environment
    if not payload.get("forceExternalHttp"):
        _apply_gpt_sovits_payload_paths(payload)
        try:
            wav_bytes, ms = GSV_WORKER.synthesize(
                clean_text=clean_text,
                ref_audio=ref_audio,
                prompt_text=prompt_text,
                prompt_lang=prompt_lang,
                speed_factor=speed,
            )
            ver = getattr(GSV_WORKER._pipeline.configs, "version", "v2") if GSV_WORKER._pipeline else "v2"
            return wav_bytes, f"GPT-SoVITS-{ver}({emotion})", ms, emotion, os.path.basename(ref_audio)
        except Exception as inproc_err:
            sys.stderr.write(f"[EllenTTSServer] In-process GPT-SoVITS failed ({inproc_err}), trying HTTP api_v2...\n")
            sys.stderr.flush()

    url = payload.get("gptSovitsUrl") or "http://127.0.0.1:9880/tts"
    req_body = json.dumps(
        {
            "text": clean_text,
            "text_lang": payload.get("textLang", "zh"),
            "ref_audio_path": ref_audio,
            "prompt_text": prompt_text,
            "prompt_lang": prompt_lang,
            "speed_factor": speed,
            "media_type": "wav",
            "streaming_mode": False,
        },
        ensure_ascii=False,
    ).encode("utf-8")

    t0 = time.perf_counter()
    req = urllib.request.Request(url, data=req_body, headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=float(payload.get("timeoutSeconds", 30))) as resp:
        wav_bytes = resp.read()
    ms = int((time.perf_counter() - t0) * 1000)
    if len(wav_bytes) < 44 or wav_bytes[:4] not in (b"RIFF", b"RIFX"):
        raise RuntimeError("GPT-SoVITS endpoint did not return a valid RIFF/WAVE payload.")
    return wav_bytes, f"GPT-SoVITS-HTTP({emotion})", ms, emotion, os.path.basename(ref_audio)


class TtsRequestHandler(BaseHTTPRequestHandler):
    def log_message(self, format_str, *args):
        sys.stderr.write("[EllenTTSServer] " + (format_str % args) + "\n")
        sys.stderr.flush()

    def _send_json(self, status: int, data: dict):
        body = json.dumps(data, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.startswith("/health"):
            emotions = list(load_emotion_refs().keys())
            self._send_json(
                200,
                {
                    "ok": True,
                    "backend": "gpt_sovits" if _has_default_gpt_sovits_config() else "onecore",
                    "gptSovitsReady": GSV_WORKER._pipeline is not None,
                    "emotions": emotions,
                    "voices": ONECORE_WORKER.voices,
                },
            )
            return
        self._send_json(404, {"ok": False, "error": "Not found"})

    def do_POST(self):
        if not self.path.startswith("/tts"):
            self._send_json(404, {"ok": False, "error": "Not found"})
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length) if length > 0 else b"{}"
            payload = json.loads(raw.decode("utf-8"))
            text = str(payload.get("text", "")).strip()
            if not text:
                self._send_json(400, {"ok": False, "error": "Missing text"})
                return

            backend = _resolve_backend(payload)
            if backend == "gpt_sovits":
                wav_bytes, voice_used, ms, emotion, _ref_name = synthesize_gpt_sovits(payload)
            else:
                voice = str(payload.get("voice", "Huihui"))
                rate = float(payload.get("rate", 0.96))
                wav_bytes, voice_used, ms = ONECORE_WORKER.synthesize(text, voice=voice, rate=rate)
                emotion = "calm"

            self.send_response(200)
            self.send_header("Content-Type", "audio/wav")
            self.send_header("Content-Length", str(len(wav_bytes)))
            self.send_header("X-Tts-Voice", voice_used)
            self.send_header("X-Tts-Emotion", emotion)
            self.send_header("X-Tts-Latency-Ms", str(ms))
            self.end_headers()
            self.wfile.write(wav_bytes)
        except Exception as exc:
            self._send_json(500, {"ok": False, "error": str(exc)})


def _tts_process_ram_mb() -> float:
    if sys.platform != "win32":
        return 0.0
    try:
        from ctypes import wintypes

        class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
            _fields_ = [
                ("cb", wintypes.DWORD),
                ("PageFaultCount", wintypes.DWORD),
                ("PeakWorkingSetSize", ctypes.c_size_t),
                ("WorkingSetSize", ctypes.c_size_t),
                ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                ("PagefileUsage", ctypes.c_size_t),
                ("PeakPagefileUsage", ctypes.c_size_t),
            ]

        counters = PROCESS_MEMORY_COUNTERS()
        counters.cb = ctypes.sizeof(PROCESS_MEMORY_COUNTERS)
        k32 = ctypes.WinDLL("kernel32")
        psapi = ctypes.WinDLL("psapi")
        k32.GetCurrentProcess.restype = ctypes.c_void_p
        psapi.GetProcessMemoryInfo.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wintypes.DWORD]
        psapi.GetProcessMemoryInfo.restype = wintypes.BOOL
        if psapi.GetProcessMemoryInfo(k32.GetCurrentProcess(), ctypes.byref(counters), counters.cb):
            return round(counters.WorkingSetSize / (1024.0 * 1024.0), 1)
    except Exception:
        pass
    return 0.0


def _tts_cuda_telemetry() -> tuple[str, float]:
    try:
        torch = sys.modules.get("torch")
        if torch is not None and torch.cuda.is_available():
            reserved = torch.cuda.memory_reserved(0)
            allocated = torch.cuda.memory_allocated(0)
            vram_mb = round(max(reserved, allocated) / (1024.0 * 1024.0), 1)
            return ("cuda" if vram_mb > 0.0 else "cpu"), vram_mb
    except Exception:
        pass
    return "cpu", 0.0


def run_stdio_loop(preload_gpt_sovits: bool = False, preload_async: bool = False):
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stdin.reconfigure(encoding="utf-8")
    emotions = list(load_emotion_refs().keys())
    if preload_gpt_sovits and _has_default_gpt_sovits_config():
        try:
            GSV_WORKER.ensure_loaded()
        except Exception as e:
            sys.stderr.write(f"[EllenTTSServer] Preload warning: {e}\n")
            sys.stderr.flush()
    elif preload_async and _has_default_gpt_sovits_config():
        def _bg_preload():
            try:
                with GSV_WORKER._lock:
                    GSV_WORKER.ensure_loaded()
            except Exception as e:
                sys.stderr.write(f"[EllenTTSServer] Async preload warning: {e}\n")
                sys.stderr.flush()
        threading.Thread(target=_bg_preload, daemon=True).start()

    ready_msg = json.dumps(
        {
            "ok": True,
            "backend": "gpt_sovits" if _has_default_gpt_sovits_config() else "onecore",
            "emotions": emotions,
        },
        ensure_ascii=False,
    )
    sys.stdout.write("READY:" + ready_msg + "\n")
    sys.stdout.flush()

    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            payload = json.loads(line)
            op = str(payload.get("op", "")).strip().lower()
            backend = _resolve_backend(payload)
            if op == "prewarm":
                if backend == "gpt_sovits":
                    _apply_gpt_sovits_payload_paths(payload)
                    ref_audio, prompt_text, prompt_lang = resolve_emotion_reference("calm", payload)
                    if not ref_audio or not os.path.isfile(ref_audio):
                        raise FileNotFoundError(f"GPT-SoVITS reference audio not found for prewarm: {ref_audio}")
                    already_warm, ms = GSV_WORKER.prewarm(ref_audio, prompt_text, prompt_lang)
                else:
                    already_warm = False
                    _, _, ms = ONECORE_WORKER.synthesize(
                        "你好。",
                        voice=str(payload.get("voice", "Huihui")),
                        rate=float(payload.get("rate", 0.96)),
                    )
                device, vram_mb = _tts_cuda_telemetry()
                resp = {
                    "ok": True,
                    "prewarmed": True,
                    "alreadyWarm": already_warm,
                    "backend": backend,
                    "device": device,
                    "vramMb": vram_mb,
                    "ramMb": _tts_process_ram_mb(),
                    "ms": ms,
                }
                sys.stdout.write(json.dumps(resp, ensure_ascii=False) + "\n")
                sys.stdout.flush()
                continue

            text = str(payload.get("text", "")).strip()
            if not text:
                raise ValueError("Missing text")
            ref_name = ""
            if backend == "gpt_sovits":
                wav_bytes, voice_used, ms, emotion, ref_name = synthesize_gpt_sovits(payload)
            else:
                voice = str(payload.get("voice", "Huihui"))
                rate = float(payload.get("rate", 0.96))
                wav_bytes, voice_used, ms = ONECORE_WORKER.synthesize(text, voice=voice, rate=rate)
                emotion = "calm"

            device, vram_mb = _tts_cuda_telemetry()
            ram_mb = _tts_process_ram_mb()
            out_path = payload.get("outputPath")
            if out_path:
                os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
                with open(out_path, "wb") as f:
                    f.write(wav_bytes)
                resp = {
                    "ok": True,
                    "voice": voice_used,
                    "backend": backend,
                    "device": device,
                    "vramMb": vram_mb,
                    "ramMb": ram_mb,
                    "emotion": emotion,
                    "refAudio": ref_name,
                    "ms": ms,
                    "outputPath": out_path,
                    "bytes": len(wav_bytes),
                }
            else:
                resp = {
                    "ok": True,
                    "voice": voice_used,
                    "backend": backend,
                    "device": device,
                    "vramMb": vram_mb,
                    "ramMb": ram_mb,
                    "emotion": emotion,
                    "refAudio": ref_name,
                    "ms": ms,
                    "wavBase64": base64.b64encode(wav_bytes).decode("ascii"),
                }
        except Exception as exc:
            resp = {"ok": False, "error": str(exc)}
        sys.stdout.write(json.dumps(resp, ensure_ascii=False) + "\n")
        sys.stdout.flush()


def main():
    parser = argparse.ArgumentParser(description="Ellen Local TTS Service")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=18089)
    parser.add_argument("--stdio", action="store_true", help="Run persistent JSONL stdio service mode")
    parser.add_argument("--preload-gpt-sovits", action="store_true", help="Preload GPT-SoVITS v2 model before READY")
    parser.add_argument("--preload-async", action="store_true", help="Preload GPT-SoVITS v2 model in background after READY")
    args = parser.parse_args()

    if args.stdio:
        run_stdio_loop(preload_gpt_sovits=args.preload_gpt_sovits, preload_async=args.preload_async)
        return

    if args.preload_gpt_sovits and _has_default_gpt_sovits_config():
        GSV_WORKER.ensure_loaded()
    server = ThreadingHTTPServer((args.host, args.port), TtsRequestHandler)
    print(f"[EllenTTSServer] Listening on http://{args.host}:{args.port}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()

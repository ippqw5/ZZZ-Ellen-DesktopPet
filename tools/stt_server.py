"""Persistent local faster-whisper worker. JSON lines on stdin/stdout, diagnostics on stderr."""
import argparse
import contextlib
import ctypes
import json
import os
from pathlib import Path
import sys
import time

DEFAULT_INITIAL_PROMPT = "简体中文。艾莲，圆鲨鲨，绳匠，绝区零，校服，女仆装，Codex，Antigravity，DeepSeek，MCP，subagent。"
_DLL_DIR_HANDLES: list[object] = []


def _register_nvidia_dll_dirs() -> None:
    """Make pip-installed nvidia-cublas-cu12 / nvidia-cudnn-cu12 DLLs discoverable on Windows."""
    if sys.platform != "win32":
        return
    seen: set[str] = set()
    candidates: list[Path] = []
    for entry in sys.path:
        if not entry:
            continue
        nvidia_root = Path(entry) / "nvidia"
        if not nvidia_root.is_dir():
            continue
        for sub in ("cublas", "cudnn", "cuda_runtime"):
            bin_dir = nvidia_root / sub / "bin"
            if bin_dir.is_dir():
                candidates.append(bin_dir)
    if not candidates:
        return
    current_path = os.environ.get("PATH", "")
    path_parts = [p for p in current_path.split(os.pathsep) if p]
    prepend: list[str] = []
    for bin_dir in candidates:
        resolved = str(bin_dir.resolve())
        key = resolved.lower()
        if key in seen:
            continue
        seen.add(key)
        try:
            if hasattr(os, "add_dll_directory"):
                _DLL_DIR_HANDLES.append(os.add_dll_directory(resolved))
        except OSError:
            pass
        if all(p.lower() != key for p in path_parts):
            prepend.append(resolved)
    if prepend:
        os.environ["PATH"] = os.pathsep.join(prepend + path_parts)


def _process_ram_mb() -> float:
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
        handle = k32.GetCurrentProcess()
        if psapi.GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb):
            return round(counters.WorkingSetSize / (1024.0 * 1024.0), 1)
    except Exception:
        pass
    return 0.0


def _nvml_gpu_mem_mb() -> tuple[float, float] | None:
    if sys.platform != "win32":
        return None
    nvml = None
    initialized = False
    try:
        nvml = ctypes.WinDLL("nvml.dll")
        if nvml.nvmlInit_v2() != 0:
            return None
        initialized = True
        handle = ctypes.c_void_p()
        if nvml.nvmlDeviceGetHandleByIndex_v2(0, ctypes.byref(handle)) != 0:
            return None

        class MemInfo(ctypes.Structure):
            _fields_ = [
                ("total", ctypes.c_ulonglong),
                ("free", ctypes.c_ulonglong),
                ("used", ctypes.c_ulonglong),
            ]

        info = MemInfo()
        if nvml.nvmlDeviceGetMemoryInfo(handle, ctypes.byref(info)) != 0:
            return None
        return (
            round(info.used / (1024.0 * 1024.0), 1),
            round(info.total / (1024.0 * 1024.0), 1),
        )
    except Exception:
        return None
    finally:
        if initialized and nvml is not None:
            try:
                nvml.nvmlShutdown()
            except Exception:
                pass


def _resolve_device_and_compute(device: str, compute_type: str) -> tuple[str, str]:
    dev = (device or "auto").strip().lower()
    comp = (compute_type or "auto").strip().lower()
    if dev == "auto":
        try:
            import ctranslate2
            if ctranslate2.get_cuda_device_count() > 0:
                dev = "cuda"
            else:
                dev = "cpu"
        except Exception:
            dev = "cpu"
    if comp in ("", "auto"):
        comp = "float16" if dev == "cuda" else "int8"
    return dev, comp


def _load_model(model_name: str, device: str, compute_type: str, download_root: str | None):
    _register_nvidia_dll_dirs()
    from faster_whisper import WhisperModel

    dev, comp = _resolve_device_and_compute(device, compute_type)
    gpu_before = _nvml_gpu_mem_mb() if dev == "cuda" else None
    t0 = time.perf_counter()
    try:
        model = WhisperModel(
            model_name,
            device=dev,
            compute_type=comp,
            download_root=download_root,
            cpu_threads=4,
        )
        load_s = time.perf_counter() - t0
        gpu_after = _nvml_gpu_mem_mb() if dev == "cuda" else None
        vram_mb = 0.0
        gpu_used_mb = 0.0
        gpu_total_mb = 0.0
        if gpu_after is not None:
            gpu_used_mb, gpu_total_mb = gpu_after
            if gpu_before is not None:
                vram_mb = round(max(0.0, gpu_after[0] - gpu_before[0]), 1)
        print(
            f"[stt] loaded model={model_name} device={dev} compute_type={comp} "
            f"vram_mb={vram_mb} load={load_s:.2f}s",
            file=sys.stderr,
            flush=True,
        )
        return model, {
            "model": model_name,
            "device": dev,
            "computeType": comp,
            "vramMb": vram_mb,
            "gpuUsedMb": gpu_used_mb,
            "gpuTotalMb": gpu_total_mb,
            "ramMb": _process_ram_mb(),
            "loadSeconds": round(load_s, 2),
            "pid": os.getpid(),
        }
    except Exception as exc:
        if dev == "cuda":
            print(
                f"[stt] CUDA load failed ({exc}), falling back to cpu/int8",
                file=sys.stderr,
                flush=True,
            )
            t_fb = time.perf_counter()
            model = WhisperModel(
                model_name,
                device="cpu",
                compute_type="int8",
                download_root=download_root,
                cpu_threads=4,
            )
            load_s = time.perf_counter() - t_fb
            print(
                f"[stt] loaded model={model_name} device=cpu compute_type=int8 load={load_s:.2f}s",
                file=sys.stderr,
                flush=True,
            )
            return model, {
                "model": model_name,
                "device": "cpu",
                "computeType": "int8",
                "vramMb": 0.0,
                "gpuUsedMb": 0.0,
                "gpuTotalMb": 0.0,
                "ramMb": _process_ram_mb(),
                "loadSeconds": round(load_s, 2),
                "pid": os.getpid(),
            }
        raise


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--model", default="small")
    parser.add_argument("--device", default="auto")
    parser.add_argument("--compute-type", default="auto")
    parser.add_argument("--beam-size", type=int, default=5)
    parser.add_argument("--language", default="zh")
    parser.add_argument("--initial-prompt", default=DEFAULT_INITIAL_PROMPT)
    parser.add_argument("--download-root", default=None)
    args = parser.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stdin.reconfigure(encoding="utf-8")

    beam_size = max(1, min(10, int(args.beam_size)))
    language = None if (args.language or "").strip().lower() in ("", "auto") else args.language.strip()
    initial_prompt = (args.initial_prompt or "").strip() or None

    with contextlib.redirect_stdout(sys.stderr):
        model, meta = _load_model(args.model, args.device, args.compute_type, args.download_root)
    meta["beamSize"] = beam_size
    print("READY " + json.dumps(meta, ensure_ascii=False, separators=(",", ":")), flush=True)
    for line in sys.stdin:
        try:
            req = json.loads(line)
            if req.get("op") == "ping":
                meta["ramMb"] = _process_ram_mb()
                print(json.dumps({"ok": True, "meta": meta}, ensure_ascii=False), flush=True)
                continue
            started = time.perf_counter()
            with contextlib.redirect_stdout(sys.stderr):
                segments, _ = model.transcribe(
                    req["wavPath"],
                    language=language,
                    beam_size=beam_size,
                    vad_filter=True,
                    condition_on_previous_text=False,
                    initial_prompt=initial_prompt,
                )
                text = "".join(s.text for s in segments if s.no_speech_prob < 0.6).strip()
            result = {
                "ok": True,
                "text": text,
                "seconds": round(time.perf_counter() - started, 3),
                "ramMb": _process_ram_mb(),
            }
        except Exception as exc:
            result = {"ok": False, "error": str(exc)}
        print(json.dumps(result, ensure_ascii=False), flush=True)


if __name__ == "__main__":
    main()

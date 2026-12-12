"""Benchmark rendering, offline voice, and voice chat on the Android debug APK."""

import argparse
import json
from pathlib import Path
import shlex
import statistics
import subprocess
import uuid


PACKAGE = "io.github.zzzellen.desktop.pet"
BENCHMARK_ACTIVITY = f"{PACKAGE}/.PerformanceBenchmarkActivity"
RENDER_SCENARIOS = {
    "standard_idle_1x": "普通待机 1×",
    "enhanced_idle_1x": "增强待机 1×",
    "enhanced_held_1x": "增强拎起 1×",
    "enhanced_idle_2x": "增强待机 2×",
}
TIERS = {"fast": "极速", "balanced": "均衡", "high": "高质"}
OVERLAY_PHASES = {
    "main_open": "主页面打开",
    "main_closed": "主页面关闭",
}


def median(runs, key):
    return statistics.median(run[key] for run in runs)


def render_row(label, runs, gpu=False):
    interval = statistics.median(run["interval_ms"]["p95"] for run in runs)
    cpu = statistics.median(run["cpu_frame_ms"]["p95"] for run in runs)
    long_frames = sum(run["intervals_over_50ms"] for run in runs)
    intervals = sum(run["frames"] - 1 for run in runs)
    first = runs[0]
    row = (f"| {label} | {first['width_px']}×{first['height_px']} | {median(runs, 'fps'):.1f} "
           f"| {interval:.1f} ms | {cpu:.2f} ms |")
    if gpu:
        timed = [run["gpu_frame_ms"] for run in runs if run.get("gpu_frame_ms")]
        row += f" {statistics.median(t['p95'] for t in timed):.2f} ms |" if timed else " — |"
    return row + f" {long_frames}/{intervals} |"


def tts_row(label, runs):
    return (f"| {label} | {median(runs, 'first_audio_ms'):.0f} ms | {median(runs, 'elapsed_ms'):.0f} ms "
            f"| {median(runs, 'audio_seconds'):.2f} s | {median(runs, 'rtf'):.3f} |")


def ollama_row(label, runs):
    return (f"| {label} | {median(runs, 'first_text_ms'):.0f} ms | {median(runs, 'elapsed_ms'):.0f} ms "
            f"| {median(runs, 'load_ms'):.0f} ms | {median(runs, 'generated_tokens'):.0f} "
            f"| {median(runs, 'tokens_per_second'):.1f} |")


def voice_chat_markdown(report):
    chat = report["voice_chat"]
    providers = ("ollama", "deepseek")
    first = {provider: [chat["first_request"][provider]] for provider in providers}
    cases = (first, chat["main_open"], chat["main_closed"])
    lines = ["", "## 语音对话", "",
             f"每格按 Ollama `{chat['ollama_model']}` / DeepSeek `{chat['deepseek_model']}` 排列。"
             f"首次各 1 轮，热对话各 {report['repeats']} 轮，取中位数。"
             f"本地 Ollama 服务就绪等待 {chat['server_ready_ms']} ms。", "",
             "| 阶段 | 指标 | 首次 · 主页面打开 | 热 · 主页面打开 | 热 · 主页面关闭 |",
             "| --- | --- | ---: | ---: | ---: |"]
    metrics = (
        ("全链路", "说完到首帧写入音轨", "speech_end_to_audio_ms", "ms", 0),
        ("", "说完到播放缓冲播完", "speech_end_to_drain_ms", "ms", 0),
        ("", "开始录音到播放缓冲播完", "capture_to_drain_ms", "ms", 0),
        ("收音与 VAD", "录音总时长", "capture_ms", "ms", 0),
        ("", "末个有声帧到停录", "vad_ms", "ms", 0),
        ("STT", "送入音频到拿到转写", "stt_ms", "ms", 0),
        ("LLM", "请求到首段可见文字", "llm_first_text_ms", "ms", 0),
        ("", "请求到首段文本送合成", "llm_to_tts_ms", "ms", 0),
        ("", "请求到回复结束", "llm_ms", "ms", 0),
        ("TTS", "送合成到首块 PCM", "tts_first_pcm_ms", "ms", 0),
        ("", "送合成到合成会话结束", "tts_ms", "ms", 0),
        ("", "生成音频时长", "audio_seconds", "s", 2),
        ("播放", "首块 PCM 到首次写入音轨", "pcm_to_audio_track_ms", "ms", 0),
    )
    for phase, label, metric, unit, digits in metrics:
        values = [" / ".join(f"{median(case[p], metric):.{digits}f}" for p in providers) for case in cases]
        lines.append(f"| {phase} | {label}（{unit}） | " + " | ".join(values) + " |")
    return lines


def shell(adb, *args):
    result = subprocess.run([*adb, "shell", shlex.join(args)], capture_output=True, encoding="utf-8", errors="replace")
    if result.returncode or "Error:" in result.stdout:
        raise RuntimeError((result.stdout + result.stderr).strip())
    return result.stdout


def wait_for_cache_file(adb, run_id, seconds):
    report_path = f"cache/ellen-performance-{run_id}.json"
    command = (f'i=0; while [ ! -f {report_path} ] && [ "$i" -lt {seconds} ]; do '
               f'sleep 1; i=$((i+1)); done; '
               f'if [ ! -f {report_path} ]; then echo "Error: timed out waiting for this benchmark"; exit 1; fi; '
               f'cat {report_path} && rm -f {report_path}')
    return shell(adb, "run-as", PACKAGE, "sh", "-c", command)


def validate_overlay(report):
    sizes = {(run["width_px"], run["height_px"]) for phase in OVERLAY_PHASES
             for key in ("render", "render_during_tts") for run in report["overlay"][phase][key]}
    if len(sizes) != 1:
        report["benchmark_error"] = "The overlay drawing buffer changed size during the comparison"


def markdown(report):
    device = report["device"]
    lines = ["# Ellen Android 性能基准", "",
             f"设备 {device['model']} · Android API {device['android_sdk']} · App {device['app_version']} · 每项 {report['repeats']} 轮"]
    thermal = report["thermal_at_start"], report["thermal_at_end"]
    if all(status is not None for status in thermal):
        lines.append(f"Android 热状态 {thermal[0]} → {thermal[1]}（0 为无热限制）。")
    overlay = report.get("overlay")
    if overlay:
        mode = "增强" if overlay["render_mode"] == "enhanced" else "普通"
        lines += ["", "## 浮窗渲染", "",
                  f"打开正式 App 主页面和关闭主页面时，均保留同一个{mode}浮窗及已加载的语音模型。",
                  f"每段 {report['repeats']} 轮，每轮渲染至少 {report['render_sample_ms'] / 1000:.1f} 秒。"
                  "CPU 帧耗时用墙钟计时，包含渲染线程等待调度的时间。", "",
                  "| 场景 | 缓冲区 | FPS | 帧间隔 P95 | CPU 帧耗时 P95 | 超过 50 ms 的间隔 |",
                  "| --- | --- | ---: | ---: | ---: | ---: |"]
        for phase, label in OVERLAY_PHASES.items():
            lines.append(render_row(label, overlay[phase]["render"]))
            lines.append(render_row(f"{label} + 均衡 TTS", overlay[phase]["render_during_tts"]))
        if report.get("voice_chat"):
            lines.extend(voice_chat_markdown(report))
        else:
            lines += ["", f"STT 输入 {overlay['stt_audio_seconds']:.2f} 秒。语音耗时取各段热运行中位数。", "",
                      "| 场景 | 进程重要性 | 屏幕刷新率 | 热转写 | TTS 首块 | TTS 总耗时 |",
                      "| --- | ---: | ---: | ---: | ---: | ---: |"]
            for phase, label in OVERLAY_PHASES.items():
                data = overlay[phase]
                lines.append(f"| {label} | {data['process_importance']} | {data['display_refresh_hz']:.0f} Hz "
                             f"| {median(data['stt'], 'elapsed_ms'):.0f} ms | {median(data['tts'], 'first_audio_ms'):.0f} ms "
                             f"| {median(data['tts'], 'elapsed_ms'):.0f} ms |")
    ollama = report.get("ollama")
    if ollama:
        server = "已运行" if ollama["server_already_running"] else "由 App 启动"
        lines += ["", "## 手机内置 Ollama", "",
                  f"模型 `{ollama['model']}` · 服务{server}，就绪等待 {ollama['server_ready_ms']} ms。",
                  f"固定输入「{ollama['prompt']}」", "",
                  "| 场景 | 首段文字 | 总耗时 | 模型加载 | 生成 token | token/s |",
                  "| --- | ---: | ---: | ---: | ---: | ---: |",
                  ollama_row("主页面打开，首次请求", [ollama["first_request"]])]
        lines.extend(ollama_row(f"{label}，热请求中位数", ollama[phase]) for phase, label in OVERLAY_PHASES.items())
        lines += ["", "首段文字和总耗时由 App 的流式客户端计时。token/s 由 Ollama 的生成 token 数除以生成耗时计算。"]
    render = report.get("render")
    if render:
        cap = render.get("frame_cap", 30)
        runs = [run for key in RENDER_SCENARIOS for run in render[key]]
        gpu = any(run.get("gpu_frame_ms") for run in runs)
        timer = next((run["gpu_timer"] for run in runs if run.get("gpu_timer")), None)
        lines += ["", "## 渲染", "",
                  f"WebView {render['webview_version']} · 屏幕 {render['display_refresh_hz']:.0f} Hz · 首个动画帧 {render['first_frame_ms']:.0f} ms"
                  f" · 帧率上限 {'不限（每次屏幕刷新渲染）' if cap == 0 else f'{cap} FPS'}",
                  f"每轮采样至少 {report['render_sample_ms'] / 1000:.1f} 秒，表格取各轮中位数，长间隔为合计。"
                  + ("" if timer else " WebView 未提供 GPU 计时扩展。"), "",
                  "| 场景 | 缓冲区 | FPS | 帧间隔 P95 | CPU 帧耗时 P95 |" + (" GPU 帧耗时 P95 |" if gpu else "")
                  + " 超过 50 ms 的间隔 |",
                  "| --- | --- | ---: | ---: | ---: |" + (" ---: |" if gpu else "") + " ---: |"]
        lines.extend(render_row(label, render[key], gpu) for key, label in RENDER_SCENARIOS.items())
        combined = report.get("enhanced_render_during_tts")
        if combined:
            lines.append(render_row("增强待机 1× + 均衡 TTS（1 轮）", [combined["render"]], gpu))
        lines += ["", "FPS 和帧间隔来自 WebView 动画回调。CPU 帧耗时包含动画更新、弹簧骨骼和 WebGL 命令提交。"
                  + ("GPU 帧耗时由 `EXT_disjoint_timer_query_webgl2` 包住一帧的绘制命令测得。" if gpu else ""),
                  f"渲染后 App 主进程 PSS 为 {render['app_pss_kb'] / 1024:.1f} MiB。"]
    voice = report.get("voice")
    if voice:
        stt = voice["stt"]
        lines += ["", "## 语音", "",
                  f"STT 输入 {stt['audio_seconds']:.2f} 秒。冷转写 {stt['cold']['elapsed_ms']} ms，"
                  f"热转写中位 {median(stt['warm'], 'elapsed_ms'):.0f} ms，热转写 RTF {median(stt['warm'], 'rtf'):.3f}。",
                  "", "| TTS | 首块生成 | 合成总耗时 | 生成音频 | RTF |",
                  "| --- | ---: | ---: | ---: | ---: |",
                  tts_row("均衡冷启动", [voice["tts"]["cold_balanced"]])]
        lines.extend(tts_row(f"{TIERS[key]}热合成", runs) for key, runs in voice["tts"]["warm"].items())
        if report.get("enhanced_render_during_tts"):
            lines.append(tts_row("均衡 + 增强渲染（1 轮）", [report["enhanced_render_during_tts"]["tts"]]))
        lines += ["", "RTF 是处理耗时与音频时长的比值。语音测试使用 WAV 文件和固定台词，TTS 以首块生成完成计时。",
                  f"语音测试后 App 主进程 PSS 为 {voice['app_pss_kb'] / 1024:.1f} MiB。"]
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--serial", help="ADB serial when multiple devices are attached")
    parser.add_argument("--suite", choices=("all", "render", "voice", "overlay"), default="all")
    parser.add_argument("--sample-ms", type=int, default=4000, help="Render sample length per run (1000–30000 ms)")
    parser.add_argument("--repeats", type=int, default=3, help="Warm runs per scenario (1–10)")
    parser.add_argument("--frame-cap", type=int, default=30,
                        help="Render suite FPS cap (0 renders on every display refresh, default 30)")
    parser.add_argument("--ollama-model", help="Also measure this installed model in the overlay suite")
    parser.add_argument("--voice-chat", action="store_true", help="Compare acoustic voice chat with the saved DeepSeek preset and Ollama")
    parser.add_argument("--output", type=Path, required=True, help="Raw JSON report")
    parser.add_argument("--markdown", type=Path, help="Optional Markdown summary")
    opts = parser.parse_args()
    if not 1000 <= opts.sample_ms <= 30000 or not 1 <= opts.repeats <= 10:
        parser.error("sample-ms must be 1000–30000 and repeats must be 1–10")
    if opts.ollama_model is not None and (opts.suite != "overlay" or not opts.ollama_model.strip()):
        parser.error("ollama-model requires --suite overlay and an installed model name")
    if opts.voice_chat and not opts.ollama_model:
        parser.error("voice-chat requires --suite overlay and --ollama-model")
    if opts.frame_cap != 30 and (opts.suite != "render" or not 0 <= opts.frame_cap <= 240):
        parser.error("frame-cap requires --suite render and must be 0–240")
    if opts.markdown and opts.output.resolve() == opts.markdown.resolve():
        parser.error("output and markdown must use different paths")
    adb = [opts.adb, "-s", opts.serial] if opts.serial else [opts.adb]
    run_id = uuid.uuid4().hex
    # Start the benchmark visibly via ADB, including on devices that suppress background Activity launches.
    seconds = 180 + opts.repeats * (60 + 4 * (opts.sample_ms + 900) // 1000)
    extras = [] if opts.ollama_model is None else ["--es", "ollama_model", opts.ollama_model.strip()]
    if opts.frame_cap != 30:
        extras += ["--ei", "frame_cap", str(opts.frame_cap)]
    if extras and opts.ollama_model and not opts.voice_chat:
        seconds += 90 * (1 + 2 * opts.repeats)
    if opts.voice_chat:
        extras += ["--ez", "voice_chat", "true"]
        seconds += 150 * (2 + 4 * opts.repeats)
    try:
        if opts.suite == "overlay":
            shell(adb, "input", "keyevent", "KEYCODE_HOME")
        else:
            shell(adb, "am", "force-stop", PACKAGE)
        # Keep the benchmark's MainActivity separate from the user's existing main page.
        task_flags = ["--activity-multiple-task"] if opts.suite == "overlay" else []
        launch = shell(adb, "am", "start", "-W", *task_flags, "-n", BENCHMARK_ACTIVITY, "--es", "suite", opts.suite,
                       "--es", "run_id", run_id, "--ei", "sample_ms", str(opts.sample_ms),
                       "--ei", "repeats", str(opts.repeats), *extras)
        if "Activity not started" in launch or "Status: timeout" in launch:
            raise RuntimeError(launch.strip())
        report = json.loads(wait_for_cache_file(adb, run_id, seconds))
        if opts.suite == "overlay" and "benchmark_error" not in report:
            validate_overlay(report)
    except (RuntimeError, ValueError) as error:
        parser.exit(1, f"Could not collect benchmark from the device: {error}\n")
    opts.output.parent.mkdir(parents=True, exist_ok=True)
    opts.output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    if "benchmark_error" in report:
        parser.exit(1, report["benchmark_error"] + "\n")

    summary = markdown(report)
    if opts.markdown:
        opts.markdown.parent.mkdir(parents=True, exist_ok=True)
        opts.markdown.write_text(summary, encoding="utf-8")
    print(summary)


if __name__ == "__main__":
    main()

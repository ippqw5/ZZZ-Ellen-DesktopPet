"""Score WAV files with the device's sherpa-onnx ASR CLI."""

import argparse
import json
from pathlib import Path, PurePosixPath
import re
import shlex
import subprocess
import sys
import unicodedata
import wave


def fold(text):
    return unicodedata.normalize("NFKC", text).casefold()


def characters(text):
    return "".join(char for char in fold(text) if char.isalnum())


def edit_distance(reference, hypothesis):
    previous = list(range(len(hypothesis) + 1))
    for row, expected in enumerate(reference, 1):
        current = [row]
        for col, actual in enumerate(hypothesis, 1):
            current.append(min(current[-1] + 1, previous[col] + 1,
                               previous[col - 1] + (expected != actual)))
        previous = current
    return previous[-1]


def term_matches(term, hypothesis):
    key = characters(term)
    if key.isascii():
        letters = r"[\s.\-]*".join(map(re.escape, key))
        return re.search(r"(?<![a-z0-9])" + letters + r"(?![a-z0-9])", fold(hypothesis)) is not None
    return key in characters(hypothesis)


def score(case, hypothesis):
    reference = characters(case["text"])
    return {
        "file": case["file"],
        "group": case.get("group", "录音对照"),
        "reference": case["text"],
        "hypothesis": hypothesis,
        "reference_chars": len(reference),
        "char_errors": edit_distance(reference, characters(hypothesis)),
        "terms": {term: term_matches(term, hypothesis) for term in case.get("terms", [])},
    }


def summary(rows):
    return {
        "clips": len(rows),
        "exact": sum(row["char_errors"] == 0 for row in rows),
        "cer": sum(row["char_errors"] for row in rows) / sum(row["reference_chars"] for row in rows),
        "terms_hit": sum(sum(row["terms"].values()) for row in rows),
        "terms_total": sum(len(row["terms"]) for row in rows),
    }


def adb_run(adb, *args):
    result = subprocess.run([*adb, *args], capture_output=True,
                            encoding="utf-8", errors="replace")
    # sherpa-onnx writes its transcript JSON and progress markers on different streams.
    output = result.stdout + "\n" + result.stderr
    if result.returncode:
        raise RuntimeError(output.strip())
    return output


def audio_paths(cases, audio_dir):
    files = [case["file"] for case in cases]
    if not files or len(files) != len(set(files)):
        raise ValueError("The manifest must list unique WAV filenames.")
    for case in cases:
        if not re.fullmatch(r"[a-zA-Z0-9_-]+\.wav", case["file"]) or not characters(case["text"]):
            raise ValueError(f"Expected a WAV basename and reference text: {case}")
    paths = [audio_dir / name for name in files]
    seconds = 0.0
    for path in paths:
        with wave.open(str(path)) as audio:
            if (audio.getnchannels(), audio.getsampwidth(), audio.getframerate()) != (1, 2, 16000):
                raise ValueError(f"Expected mono 16 kHz PCM16 WAV: {path}")
            seconds += audio.getnframes() / audio.getframerate()
    return paths, seconds


def sensevoice_command(lab, language):
    return ["env", f"LD_LIBRARY_PATH={lab / 'lib'}", str(lab / "bin/sherpa-onnx-offline"),
            f"--tokens={lab / 'models/sensevoice/tokens.txt'}",
            f"--sense-voice-model={lab / 'models/sensevoice/model.int8.onnx'}",
            f"--sense-voice-language={language}", "--sense-voice-use-itn=true",
            "--provider=cpu", "--num-threads=4", "--sample-rate=16000", "--feat-dim=80",
            "--dither=0", "--decoding-method=greedy_search"]


def zipformer_commands(lab, hotwords):
    model = lab / "models/zipformer-bilingual"
    files = ["tokens.txt", "encoder-epoch-99-avg-1.int8.onnx", "decoder-epoch-99-avg-1.onnx",
             "joiner-epoch-99-avg-1.int8.onnx"]
    command = ["env", f"LD_LIBRARY_PATH={lab / 'lib'}", str(lab / "bin/sherpa-onnx"),
               "--num-threads=4", "--decoding-method=modified_beam_search", "--enable-endpoint=false"]
    command.extend(f"--{flag}={model / name}" for flag, name in zip(("tokens", "encoder", "decoder", "joiner"), files))
    with_hotwords = [*command, f"--hotwords-file={hotwords}", "--modeling-unit=cjkchar+bpe",
                     f"--bpe-vocab={model / 'bpe.vocab'}", "--hotwords-score=1.5"]
    return {"zipformer": command, "zipformer_hotwords": with_hotwords}, [model / name for name in (*files, "bpe.vocab")]


def measure(adb, command, device_wavs, mode, cases, duration):
    log = adb_run(adb, "shell", shlex.join([*command, *device_wavs]))
    results = [json.loads(line) for line in log.splitlines() if re.match(r'^\{\s*"', line)]
    if mode.startswith("zipformer"):
        times = re.findall(r"^Number of threads: \d+, Elapsed seconds: ([\d.]+),", log, re.MULTILINE)
        expected_times = len(cases)
    else:
        times = re.findall(r"^Elapsed seconds: ([\d.]+) s$", log, re.MULTILINE)
        expected_times = 1
    if len(results) != len(cases) or len(times) != expected_times:
        raise RuntimeError(f"Unexpected ASR CLI output for {mode}:\n{log}")
    elapsed = sum(map(float, times))
    rows = [score(case, result["text"]) for case, result in zip(cases, results)]
    return {
        "overall": summary(rows),
        "groups": {group: summary([row for row in rows if row["group"] == group])
                   for group in dict.fromkeys(row["group"] for row in rows)},
        "decode_seconds": elapsed,
        "rtf": elapsed / duration,
        "cases": rows,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", default="adb", help="Path to adb if it is outside PATH")
    parser.add_argument("--serial", help="ADB device serial when multiple devices are attached")
    parser.add_argument("--device-lab", default="/data/local/tmp/ellen-voice-lab",
                        help="Device directory containing bin/, lib/, and models/sensevoice/")
    parser.add_argument("--manifest", type=Path, default=Path(__file__).with_name("cases.json"))
    parser.add_argument("--audio-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="Destination for the JSON report")
    parser.add_argument("--zipformer-hotwords", type=Path, help="Also compare bilingual Zipformer with and without this hotword file")
    opts = parser.parse_args()

    cases = json.loads(opts.manifest.read_text(encoding="utf-8-sig"))
    paths, duration = audio_paths(cases, opts.audio_dir)
    adb = [opts.adb, "-s", opts.serial] if opts.serial else [opts.adb]
    lab = PurePosixPath(opts.device_lab)
    model_files = [lab / "models/sensevoice/model.int8.onnx", lab / "models/sensevoice/tokens.txt"]
    commands = {mode: sensevoice_command(lab, mode) for mode in ("zh", "auto")}
    device_dir = adb_run(adb, "shell", "mktemp -d /data/local/tmp/ellen-stt-bench.XXXXXX").strip()
    device_wavs = [f"{device_dir}/{path.name}" for path in paths]
    staged = list(device_wavs)
    try:
        adb_run(adb, "push", *(str(path) for path in paths), f"{device_dir}/")
        if opts.zipformer_hotwords:
            hotwords = f"{device_dir}/hotwords.txt"
            staged.append(hotwords)
            adb_run(adb, "push", str(opts.zipformer_hotwords), hotwords)
            zip_commands, zip_files = zipformer_commands(lab, hotwords)
            commands.update(zip_commands)
            model_files.extend(zip_files)
        model_hashes = adb_run(adb, "shell", shlex.join(["sha256sum", *map(str, model_files)]))
        modes = {mode: measure(adb, command, device_wavs, mode, cases, duration)
                 for mode, command in commands.items()}
    finally:
        try:
            adb_run(adb, "shell", shlex.join(["rm", "-f", *staged]) + " && " +
                    shlex.join(["rmdir", device_dir]))
        except RuntimeError as error:
            print(f"Could not clean up {device_dir}: {error}", file=sys.stderr)

    report = {"audio_dir": str(opts.audio_dir), "audio_seconds": duration,
              "model_sha256": dict((str(PurePosixPath(name).relative_to(lab / "models")), digest) for digest, name in
                                   (line.split(maxsplit=1) for line in model_hashes.splitlines() if line)),
              "modes": modes}
    if opts.zipformer_hotwords:
        report["zipformer_hotwords"] = opts.zipformer_hotwords.read_text(encoding="utf-8-sig").splitlines()
    opts.output.parent.mkdir(parents=True, exist_ok=True)
    opts.output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    for lang, mode in modes.items():
        stats = mode["overall"]
        print(f"{lang:4}  CER {stats['cer']:.1%}  exact {stats['exact']}/{stats['clips']}  "
              f"terms {stats['terms_hit']}/{stats['terms_total']}  RTF {mode['rtf']:.3f}")
    print(opts.output)


if __name__ == "__main__":
    main()

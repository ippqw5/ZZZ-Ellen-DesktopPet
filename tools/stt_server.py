"""Persistent local faster-whisper worker. JSON lines on stdin/stdout, diagnostics on stderr."""
import argparse
import contextlib
import json
import sys
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--model', default='small')
    parser.add_argument('--device', default='cpu')
    parser.add_argument('--compute-type', default='int8')
    parser.add_argument('--download-root', default=None)
    args = parser.parse_args()
    sys.stdout.reconfigure(encoding='utf-8')
    sys.stdin.reconfigure(encoding='utf-8')
    with contextlib.redirect_stdout(sys.stderr):
        from faster_whisper import WhisperModel
        model = WhisperModel(args.model, device=args.device, compute_type=args.compute_type,
                             download_root=args.download_root, cpu_threads=4)
    print('READY', flush=True)
    for line in sys.stdin:
        try:
            req = json.loads(line)
            started = time.perf_counter()
            with contextlib.redirect_stdout(sys.stderr):
                segments, _ = model.transcribe(req['wavPath'], language='zh', beam_size=1,
                                               vad_filter=True, condition_on_previous_text=False,
                                               initial_prompt='简体中文。艾莲，绳匠，绝区零。')
                text = ''.join(s.text for s in segments if s.no_speech_prob < 0.6).strip()
            result = {'ok': True, 'text': text, 'seconds': time.perf_counter() - started}
        except Exception as exc:
            result = {'ok': False, 'error': str(exc)}
        print(json.dumps(result, ensure_ascii=False), flush=True)


if __name__ == '__main__':
    main()

"""Publish Codex lifecycle state to Ellen Desktop Pet via LocalServer HTTP or fallback event file."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import sys
from tempfile import NamedTemporaryFile
import time
import urllib.error
import urllib.request


STATES = {
    "UserPromptSubmit": "running",
    "PreToolUse": "running",
    "PostToolUse": "running",
    "PermissionRequest": "waiting",
    "Stop": "completed",
    "Interrupt": "interrupted",
    "SessionEnd": "idle",
}


def discover_runtime_paths() -> list[Path]:
    candidates: list[Path] = []
    if env_path := os.environ.get("ELLEN_RUNTIME_JSON", "").strip():
        candidates.append(Path(env_path))
    here = Path(__file__).resolve()
    if len(here.parents) >= 3:
        repo_root = here.parents[2]
        candidates.append(repo_root / "build" / "Release" / "config" / "ellen" / "runtime.json")
    if local := os.environ.get("LOCALAPPDATA", "").strip():
        candidates.append(Path(local) / "ZZZ-Ellen-DesktopPet" / "ellen" / "runtime.json")
    seen: set[str] = set()
    unique: list[Path] = []
    for p in candidates:
        key = str(p).lower()
        if key not in seen:
            seen.add(key)
            unique.append(p)
    return unique


def post_event_http(payload: dict) -> bool:
    for rt_path in discover_runtime_paths():
        if not rt_path.is_file():
            continue
        try:
            rt = json.loads(rt_path.read_text(encoding="utf-8-sig"))
            port = int(rt.get("port") or 0)
            token = str(rt.get("token") or "")
            if not port or not token:
                continue
            body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            req = urllib.request.Request(
                f"http://127.0.0.1:{port}/v1/events",
                data=body,
                headers={
                    "Authorization": f"Bearer {token}",
                    "Content-Type": "application/json; charset=utf-8",
                },
                method="POST",
            )
            with urllib.request.urlopen(req, timeout=1.5) as resp:
                if 200 <= resp.status < 300:
                    return True
        except Exception:
            continue
    return False


def write_event_file(session: str, payload: dict) -> None:
    profile = Path(os.environ.get("LOCALAPPDATA", Path.home()))
    default = profile / "ZZZ-Ellen-DesktopPet" / "ellen" / "work" / "events"
    override = os.environ.get("ELLEN_AGENT_EVENTS") or os.environ.get("ELLEN_CODEX_EVENTS")
    target = Path(override) if override else default
    target.mkdir(parents=True, exist_ok=True)
    name = hashlib.sha256(session.encode("utf-8")).hexdigest() + ".json"
    temp = None
    try:
        with NamedTemporaryFile(dir=target, suffix=".tmp", delete=False, mode="w", encoding="utf-8") as output:
            temp = Path(output.name)
            json.dump(payload, output, ensure_ascii=False)
        temp.replace(target / name)
    finally:
        if temp is not None:
            temp.unlink(missing_ok=True)


def publish(event: dict) -> None:
    if not isinstance(event, dict):
        return
    state = STATES.get(event.get("hook_event_name"))
    session = event.get("session_id")
    if state is None or not isinstance(session, str) or not session:
        return
    cwd = str(event.get("cwd") or "")
    title = str(event.get("title") or "").strip() or (Path(cwd).name if cwd else "")
    payload = {
        "agent": "codex",
        "externalId": session,
        "title": title,
        "state": state,
        "workspace": cwd,
        "openUrl": f"codex://threads/{session}",
        "pid": os.getppid(),
        "ttlMs": 600000,
        "updatedMs": time.time_ns() // 1_000_000,
    }
    if not post_event_http(payload):
        write_event_file(session, payload)


if __name__ == "__main__":
    try:
        raw = sys.stdin.buffer.read().decode("utf-8")
        if raw.strip():
            publish(json.loads(raw))
    except Exception:
        # An optional status observer must never block a Codex turn.
        pass

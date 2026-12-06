#!/usr/bin/env python3
"""Minimal zero-dependency stdio MCP server forwarding Ellen pet tools to LocalServer."""

from __future__ import annotations

import argparse
import base64
import json
import os
from pathlib import Path
import sys
import urllib.error
import urllib.parse
import urllib.request

SERVER_INFO = {"name": "ellen-pet", "version": "1.0.0"}
PROTOCOL_VERSION = "2024-11-05"

CLI_RUNTIME_PATH: Path | None = None
CLI_SOURCE: str = "mcp"

TOOLS = [
    {
        "name": "ellen_set_pose",
        "description": "Change Ellen's 3D desktop pose or animation state.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "pose": {
                    "type": "string",
                    "enum": ["seated", "stand", "campus", "relaxed", "thinking", "curious", "auto"],
                    "description": "Target pose: seated (sit and rest), stand (stand up), campus, relaxed, thinking, curious, or auto (resume auto-cycle).",
                }
            },
            "required": ["pose"],
        },
        "annotations": {"readOnlyHint": False, "destructiveHint": False, "idempotentHint": True, "openWorldHint": False},
    },
    {
        "name": "ellen_set_outfit",
        "description": "Change Ellen's 3D outfit.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "outfit": {
                    "type": "string",
                    "enum": ["school", "maid"],
                    "description": "Target outfit: school (校服) or maid (女仆装).",
                }
            },
            "required": ["outfit"],
        },
        "annotations": {"readOnlyHint": False, "destructiveHint": False, "idempotentHint": True, "openWorldHint": False},
    },
    {
        "name": "ellen_speak",
        "description": "Make Ellen speak aloud with TTS and show a speech bubble on the desktop.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "text": {
                    "type": "string",
                    "description": "Short spoken line in Ellen's voice.",
                },
                "emotion": {
                    "type": "string",
                    "enum": ["calm", "lazy", "happy", "tsundere", "serious"],
                    "description": "Optional voice emotion bucket.",
                },
            },
            "required": ["text"],
        },
        "annotations": {"readOnlyHint": False, "destructiveHint": False, "idempotentHint": False, "openWorldHint": False},
    },
    {
        "name": "ellen_memory_save",
        "description": "Save or update a long-term user preference, nickname, habit, or agreement in Ellen's shared memory.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "key": {
                    "type": "string",
                    "description": "Short unique key describing the memory topic (e.g. '饮品偏好', '称呼').",
                },
                "value": {
                    "type": "string",
                    "description": "Concise fact or preference to remember.",
                },
                "category": {
                    "type": "string",
                    "enum": ["preference", "profile", "habit", "agreement", "note"],
                    "description": "Optional memory category (default: preference).",
                },
            },
            "required": ["key", "value"],
        },
        "annotations": {"readOnlyHint": False, "destructiveHint": False, "idempotentHint": True, "openWorldHint": False},
    },
    {
        "name": "ellen_memory_forget",
        "description": "Remove an entry from Ellen's shared long-term memory by key.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "key": {
                    "type": "string",
                    "description": "Memory key (or id) to forget.",
                }
            },
            "required": ["key"],
        },
        "annotations": {"readOnlyHint": False, "destructiveHint": False, "idempotentHint": True, "openWorldHint": False},
    },
    {
        "name": "ellen_capture_screen",
        "description": (
            "Capture a screenshot of the user's current Windows desktop screen or active window "
            "so Ellen can visually inspect what is on screen (errors, apps, code, web pages, games, UI). "
            "Returns both an inline MCP image block and the saved PNG file path with active window title."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "target": {
                    "type": "string",
                    "enum": ["screen", "active_window", "virtual"],
                    "description": "Capture target: 'screen' (default, monitor of the active window), 'active_window' (foreground non-Ellen window), or 'virtual' (all monitors).",
                },
                "maxWidth": {
                    "type": "integer",
                    "description": "Optional maximum output width in pixels (default 1600, range 320-2560).",
                },
            },
        },
        "annotations": {"readOnlyHint": True, "destructiveHint": False, "idempotentHint": True, "openWorldHint": False},
    },
]


def discover_runtime_candidates() -> list[Path]:
    candidates: list[Path] = []
    if CLI_RUNTIME_PATH is not None:
        candidates.append(CLI_RUNTIME_PATH)
    if env_path := os.environ.get("ELLEN_RUNTIME_JSON", "").strip():
        candidates.append(Path(env_path))
    here = Path(__file__).resolve().parent
    candidates.append(here / "config" / "ellen" / "runtime.json")
    candidates.append(here.parent / "build" / "Release" / "config" / "ellen" / "runtime.json")
    if local_app_data := os.environ.get("LOCALAPPDATA", "").strip():
        candidates.append(Path(local_app_data) / "ZZZ-Ellen-DesktopPet" / "ellen" / "runtime.json")
    seen: set[str] = set()
    unique: list[Path] = []
    for path in candidates:
        key = str(path).lower()
        if key not in seen:
            seen.add(key)
            unique.append(path)
    return unique


def load_runtime() -> dict:
    errors: list[str] = []
    for path in discover_runtime_candidates():
        if not path.is_file():
            continue
        try:
            data = json.loads(path.read_text(encoding="utf-8-sig"))
            if isinstance(data, dict) and data.get("port") and data.get("token"):
                return data
        except Exception as exc:
            errors.append(f"{path}: {exc}")
    detail = f" ({'; '.join(errors)})" if errors else ""
    raise RuntimeError(
        "Ellen desktop pet is not running or runtime.json was not found" + detail
    )


def call_local_server(method: str, path: str, body: dict | None = None) -> dict:
    runtime = load_runtime()
    port = int(runtime["port"])
    token = str(runtime["token"])
    url = f"http://127.0.0.1:{port}{path}"
    data = None if body is None else json.dumps(body, ensure_ascii=False).encode("utf-8")
    headers = {
        "Authorization": f"Bearer {token}",
        "Accept": "application/json",
    }
    if data is not None:
        headers["Content-Type"] = "application/json; charset=utf-8"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
            return json.loads(raw) if raw.strip() else {"ok": True}
    except urllib.error.HTTPError as err:
        raw = err.read().decode("utf-8", errors="replace")
        raise RuntimeError(f"Ellen LocalServer HTTP {err.code}: {raw}") from err
    except urllib.error.URLError as err:
        raise RuntimeError(f"Cannot connect to Ellen LocalServer on 127.0.0.1:{port}: {err}") from err


def execute_tool(name: str, arguments: dict) -> dict:
    args = arguments if isinstance(arguments, dict) else {}
    if name == "ellen_set_pose":
        pose = str(args.get("pose", "")).strip()
        if not pose:
            raise ValueError("Missing required argument: pose")
        return call_local_server("POST", "/v1/control", {"pose": pose})
    if name == "ellen_set_outfit":
        outfit = str(args.get("outfit", "")).strip()
        if not outfit:
            raise ValueError("Missing required argument: outfit")
        return call_local_server("POST", "/v1/control", {"outfit": outfit})
    if name == "ellen_speak":
        text = str(args.get("text", "")).strip()
        if not text:
            raise ValueError("Missing required argument: text")
        speak_obj: dict = {"text": text}
        if emotion := str(args.get("emotion", "")).strip():
            speak_obj["emotion"] = emotion
        return call_local_server("POST", "/v1/control", {"speak": speak_obj, "bubble": text})
    if name == "ellen_memory_save":
        key = str(args.get("key", "")).strip()
        value = str(args.get("value", "")).strip()
        if not key or not value:
            raise ValueError("Missing required arguments: key and value")
        payload = {
            "key": key,
            "value": value,
            "category": str(args.get("category", "") or "preference").strip(),
            "source": os.environ.get("ELLEN_MCP_SOURCE", "") or CLI_SOURCE,
        }
        return call_local_server("POST", "/v1/memory", payload)
    if name == "ellen_memory_forget":
        key = str(args.get("key", "")).strip()
        if not key:
            raise ValueError("Missing required argument: key")
        query = urllib.parse.urlencode({"key": key})
        return call_local_server("DELETE", f"/v1/memory?{query}", {"key": key})
    if name == "ellen_capture_screen":
        payload: dict = {}
        if target := str(args.get("target", "")).strip():
            payload["target"] = target
        if "maxWidth" in args and args["maxWidth"] is not None:
            payload["maxWidth"] = int(args["maxWidth"])
        return call_local_server("POST", "/v1/screen/capture", payload)
    raise ValueError(f"Unknown tool: {name}")


def execute_tool_content(name: str, arguments: dict) -> list[dict]:
    result = execute_tool(name, arguments)
    content: list[dict] = []
    if name == "ellen_capture_screen" and isinstance(result, dict):
        img_path_str = str(result.get("path") or "").strip()
        if img_path_str:
            img_path = Path(img_path_str)
            try:
                raw_bytes = img_path.read_bytes()
                if raw_bytes and len(raw_bytes) <= 8 * 1024 * 1024:
                    content.append(
                        {
                            "type": "image",
                            "data": base64.b64encode(raw_bytes).decode("ascii"),
                            "mimeType": str(result.get("mimeType") or "image/png"),
                        }
                    )
            except Exception:
                pass
    content.append({"type": "text", "text": json.dumps(result, ensure_ascii=False)})
    return content


def send_message(payload: dict) -> None:
    sys.stdout.write(json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n")
    sys.stdout.flush()


def handle_request(message: dict) -> None:
    method = message.get("method")
    msg_id = message.get("id")
    params = message.get("params") or {}

    if not method or msg_id is None:
        return

    try:
        if method == "initialize":
            client_version = params.get("protocolVersion") or PROTOCOL_VERSION
            send_message(
                {
                    "jsonrpc": "2.0",
                    "id": msg_id,
                    "result": {
                        "protocolVersion": client_version,
                        "capabilities": {"tools": {"listChanged": False}},
                        "serverInfo": SERVER_INFO,
                    },
                }
            )
        elif method == "ping":
            send_message({"jsonrpc": "2.0", "id": msg_id, "result": {}})
        elif method == "tools/list":
            send_message({"jsonrpc": "2.0", "id": msg_id, "result": {"tools": TOOLS}})
        elif method == "tools/call":
            tool_name = params.get("name", "")
            tool_args = params.get("arguments") or {}
            try:
                content = execute_tool_content(tool_name, tool_args)
                send_message(
                    {
                        "jsonrpc": "2.0",
                        "id": msg_id,
                        "result": {
                            "content": content,
                            "isError": False,
                        },
                    }
                )
            except Exception as tool_err:
                send_message(
                    {
                        "jsonrpc": "2.0",
                        "id": msg_id,
                        "result": {
                            "content": [{"type": "text", "text": str(tool_err)}],
                            "isError": True,
                        },
                    }
                )
        else:
            send_message(
                {
                    "jsonrpc": "2.0",
                    "id": msg_id,
                    "error": {"code": -32601, "message": f"Method not found: {method}"},
                }
            )
    except Exception as exc:
        send_message(
            {
                "jsonrpc": "2.0",
                "id": msg_id,
                "error": {"code": -32603, "message": str(exc)},
            }
        )


def main() -> None:
    global CLI_RUNTIME_PATH, CLI_SOURCE
    parser = argparse.ArgumentParser(description="Ellen Desktop Pet stdio MCP server")
    parser.add_argument("--runtime", type=Path, default=None, help="Path to Ellen runtime.json")
    parser.add_argument("--source", type=str, default="mcp", help="Source label for memory entries")
    args = parser.parse_args()
    CLI_RUNTIME_PATH = args.runtime
    CLI_SOURCE = args.source or "mcp"

    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8")
    for raw in sys.stdin:
        line = raw.strip()
        if not line:
            continue
        try:
            message = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(message, dict):
            handle_request(message)


if __name__ == "__main__":
    main()

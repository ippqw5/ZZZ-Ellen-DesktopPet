"""Chat backend contract and transports used by Ellen's chat bridge."""

from dataclasses import dataclass
import json
import os
from pathlib import Path
import queue
import shutil
import subprocess
import sys
import threading
import time
from typing import Callable, Protocol


@dataclass(frozen=True)
class ChatTurn:
    instructions: str
    messages: list[dict]
    context: str
    query: str
    session_id: str


@dataclass(frozen=True)
class ChatReply:
    text: str
    session_id: str = ""


class ChatBackend(Protocol):
    supports_web_search: bool

    def prepare(self, options: dict) -> None: ...
    def reply(self, turn: ChatTurn, options: dict, cancelled: threading.Event,
              update: Callable[[str], None]) -> ChatReply: ...
    def close(self) -> None: ...


class Cancelled(Exception):
    pass


class LineProcess:
    def __init__(self, command, cwd, env=None):
        self.process = subprocess.Popen(
            [str(item) for item in command], cwd=cwd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True, encoding="utf-8", errors="replace", bufsize=1,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        self.lines = queue.Queue()
        self.error = ""
        threading.Thread(target=self.read_stdout, daemon=True).start()
        threading.Thread(target=self.read_stderr, daemon=True).start()

    def read_stdout(self):
        for line in self.process.stdout:
            self.lines.put(line.rstrip("\r\n"))
        self.lines.put(None)

    def read_stderr(self):
        for line in self.process.stderr:
            self.error = (self.error + line)[-2000:]

    def send(self, data):
        self.process.stdin.write(json.dumps(data, ensure_ascii=False, separators=(",", ":")) + "\n")
        self.process.stdin.flush()

    def read(self, deadline, cancelled=None):
        while time.monotonic() < deadline:
            if cancelled is not None and cancelled.is_set():
                raise Cancelled()
            try:
                line = self.lines.get(timeout=min(.1, max(0, deadline - time.monotonic())))
            except queue.Empty:
                continue
            if line is None:
                raise RuntimeError(self.error.strip() or "后台服务已退出。")
            return line
        raise TimeoutError("后台服务响应超时。")

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()


def codex_executable(setting):
    if setting:
        return Path(setting)
    npm = Path(os.environ.get("APPDATA", "")) / (
        "npm/node_modules/@openai/codex/node_modules/@openai/codex-win32-x64/vendor/x86_64-pc-windows-msvc/bin/codex.exe"
    )
    if npm.is_file():
        return npm
    return shutil.which("codex.exe") or shutil.which("codex") or Path("codex.exe")


class Codex:
    supports_web_search = True

    def __init__(self, workdir):
        self.workdir = workdir
        self.worker = None
        self.thread_id = ""
        self.sequence = 0

    def close(self):
        if self.worker:
            self.worker.close()
        self.worker = None
        self.thread_id = ""

    def rpc(self, method, params, deadline, cancelled=None, notice=lambda _: None):
        self.sequence += 1
        request = self.sequence
        self.worker.send({"id": request, "method": method, "params": params})
        while True:
            message = json.loads(self.worker.read(deadline, cancelled))
            if message.get("id") == request and "method" not in message:
                if "error" in message:
                    raise RuntimeError(message["error"].get("message", "Codex 请求失败。"))
                return message.get("result", {})
            self.notification(message, notice)

    def notification(self, message, receive):
        if "method" in message and "id" in message:
            self.worker.send({"id": message["id"], "error": {"code": -32601, "message": "Unavailable in character chat"}})
        elif "method" in message:
            receive(message)

    def prepare(self, config, cancelled=None):
        if self.worker and self.worker.process.poll() is None:
            return
        self.close()
        self.workdir.mkdir(parents=True, exist_ok=True)
        command = [codex_executable(config.get("executable", "")), "app-server", "--stdio",
                   "-c", "project_doc_max_bytes=0", "-c", 'personality="none"',
                   "-c", 'approval_policy="never"', "-c", 'sandbox_mode="read-only"',
                   "-c", 'web_search="live"' if config.get("webSearchEnabled", True) else 'web_search="disabled"']
        for name in ("shell_tool", "shell_snapshot", "unified_exec", "apps", "hooks", "plugins",
                     "multi_agent", "browser_use", "computer_use", "image_generation", "view_image"):
            command.extend(("--disable", name))
        self.worker = LineProcess(command, self.workdir)
        try:
            self.rpc("initialize", {"clientInfo": {"name": "zzz_ellen_desktop_pet", "title": "ZZZ-Ellen-DesktopPet",
                                                     "version": "0.1.0"}}, time.monotonic() + 15, cancelled)
            self.worker.send({"method": "initialized", "params": {}})
            result = self.rpc("config/read", {"includeLayers": False}, time.monotonic() + 15, cancelled)
            servers = result.get("config", {}).get("mcp_servers", {})
            self.config = {f"mcp_servers.{name}.enabled": False for name in servers}
        except Exception:
            self.close()
            raise

    def thread(self, config, instructions, resume, cancelled):
        self.prepare(config, cancelled)
        if resume and resume == self.thread_id:
            return resume, True
        params = {
            "model": config.get("model") or "gpt-6.2-sol", "approvalPolicy": "never",
            "sandbox": "read-only", "personality": "none", "baseInstructions": instructions,
            "config": {**self.config, "web_search": "live" if config.get("webSearchEnabled", True) else "disabled"},
        }
        if resume:
            try:
                result = self.rpc("thread/resume", {**params, "threadId": resume}, time.monotonic() + 20, cancelled)
                self.thread_id = result["thread"]["id"]
                return self.thread_id, True
            except Cancelled:
                raise
            except (RuntimeError, TimeoutError, KeyError):
                pass
        self.thread_id = self.rpc("thread/start", params, time.monotonic() + 20, cancelled)["thread"]["id"]
        return self.thread_id, False

    def reply(self, request, options, cancelled, update):
        if cancelled.is_set():
            raise Cancelled()
        session, resumed = self.thread(options, request.instructions, request.session_id, cancelled)
        prompt = request.context
        if request.messages and not resumed:
            prompt += "[此前已完成的对话]\n" + json.dumps(request.messages, ensure_ascii=False) + "\n"
        text = self.turn(session, options, prompt + "[本轮用户消息]\n" + request.query, cancelled, update)
        return ChatReply(text, session)

    def turn(self, thread_id, config, prompt, cancelled, delta):
        allowed = {"agentMessage", "userMessage", "reasoning", "error"}
        if config.get("webSearchEnabled", True):
            allowed.add("webSearch")
        raw = ""
        speakable = set()
        turn_id = None
        completed = None

        def receive(message):
            nonlocal raw, turn_id, completed
            params = message.get("params", {})
            if params.get("threadId") not in (None, thread_id):
                return
            if turn_id and params.get("turnId") not in (None, turn_id):
                return
            method = message["method"]
            if method in ("turn/started", "turn/completed"):
                turn = params.get("turn", {})
                if turn_id and turn.get("id") != turn_id:
                    return
                turn_id = turn.get("id")
                if method == "turn/completed":
                    completed = turn
            if method in ("item/started", "item/completed"):
                item = params["item"]
                kind = item.get("type")
                if kind not in allowed:
                    raise RuntimeError("聊天服务尝试了非对话操作。")
                if kind == "agentMessage" and item.get("phase") != "commentary":
                    speakable.add(item["id"])
                    if method == "item/completed":
                        raw = item.get("text", raw)
            if method == "item/agentMessage/delta" and params.get("itemId") in speakable:
                raw += params.get("delta", "")
                delta(raw)

        deadline = time.monotonic() + max(15, int(config.get("timeoutSeconds", 120)))
        try:
            started = self.rpc("turn/start", {
                "threadId": thread_id, "input": [{"type": "text", "text": prompt}],
                "model": config.get("model") or "gpt-6.2-sol", "effort": config.get("reasoningEffort") or "low",
            }, deadline, cancelled, receive)
            turn_id = started["turn"]["id"]
            while completed is None:
                self.notification(json.loads(self.worker.read(deadline, cancelled)), receive)
            if completed.get("status") != "completed" or not raw.strip():
                reason = (completed.get("error") or {}).get("message")
                raise RuntimeError(reason or "Codex 未完成本轮回复。")
            return raw
        except Exception:
            if turn_id and self.worker:
                try:
                    self.rpc("turn/interrupt", {"threadId": thread_id, "turnId": turn_id}, time.monotonic() + 1)
                except Exception:
                    pass
            self.close()
            raise


DEEPSEEK_CREDENTIALS = ("ZZZ-Ellen-DesktopPet/DeepSeek",)
DSH_DISABLED_PLUGINS = (
    "tool-bash", "tool-pwsh", "tool-jobs", "tool-fs", "tool-fs-search",
    "tool-skill", "tool-agent-team", "tool-subagent", "tool-subagent-fork",
    "tool-subagent-control", "tool-workflow", "tool-todo", "tool-goal",
    "tool-working-directory", "plan-mode", "user-questions", "mcp-resources",
    "agent-instructions", "session-title-llm", "hmr", "remote-access",
)


def windows_credential(target):
    import ctypes
    from ctypes import wintypes

    class Credential(ctypes.Structure):
        _fields_ = [
            ("flags", wintypes.DWORD), ("type", wintypes.DWORD), ("target", wintypes.LPWSTR),
            ("comment", wintypes.LPWSTR), ("written", wintypes.FILETIME), ("size", wintypes.DWORD),
            ("blob", ctypes.c_void_p), ("persist", wintypes.DWORD), ("attributes_count", wintypes.DWORD),
            ("attributes", ctypes.c_void_p), ("alias", wintypes.LPWSTR), ("username", wintypes.LPWSTR),
        ]

    advapi = ctypes.WinDLL("Advapi32", use_last_error=True)
    advapi.CredReadW.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                 ctypes.POINTER(ctypes.POINTER(Credential)))
    advapi.CredReadW.restype = wintypes.BOOL
    advapi.CredFree.argtypes = (ctypes.c_void_p,)
    advapi.CredFree.restype = None
    result = ctypes.POINTER(Credential)()
    if not advapi.CredReadW(target, 1, 0, ctypes.byref(result)):  # CRED_TYPE_GENERIC
        if ctypes.get_last_error() == 1168:  # ERROR_NOT_FOUND
            return ""
        raise RuntimeError("无法读取 Windows 凭据管理器中的 DeepSeek 密钥。")
    try:
        secret = ctypes.string_at(result.contents.blob, result.contents.size)
        return secret.decode("utf-16-le").rstrip("\0")
    finally:
        advapi.CredFree(result)


def dsh_command(setting):
    if setting:
        exe = Path(setting)
        if exe.suffix.lower() in (".js", ".mjs"):
            return [shutil.which("node") or "node", exe]
        return [exe]
    npm_bin = Path(os.environ.get("APPDATA", "")) / "npm/node_modules/@deepseek-ai/dsh/lib/bin.js"
    node = shutil.which("node")
    if npm_bin.is_file() and node:
        return [node, npm_bin]
    if cmd := (shutil.which("dsh.cmd") or shutil.which("dsh")):
        return [cmd]
    raise RuntimeError("未找到 dsh，请先运行 npm install -g @deepseek-ai/dsh。")


def normalize_dsh_model(model):
    return (model or "").strip() or "deepseek-flash"


class Dsh:
    """DeepSeek Harness (dsh) agent backend over ACP (Agent Client Protocol) stdio."""

    supports_web_search = True

    def __init__(self, workdir):
        self.workdir = workdir
        self.worker = None
        self.session_id = ""
        self.sequence = 0
        self.patch_signature = None

    def close(self):
        if self.worker:
            self.worker.close()
        self.worker = None
        self.session_id = ""
        self.patch_signature = None

    def _build_env(self, config):
        env = os.environ.copy()
        key_name = config.get("apiKeyEnv") or "DEEPSEEK_API_KEY"
        key = env.get(key_name, "").strip()
        if not key and sys.platform == "win32" and key_name == "DEEPSEEK_API_KEY":
            for cred_target in DEEPSEEK_CREDENTIALS:
                key = windows_credential(cred_target).strip()
                if key:
                    break
        if key:
            env["DEEPSEEK_API_KEY"] = key
            env[key_name] = key
        return env

    def _write_patch(self, instructions, config):
        self.workdir.mkdir(parents=True, exist_ok=True)
        model = normalize_dsh_model(config.get("model"))
        web_enabled = bool(config.get("webSearchEnabled", True))
        lines = []
        for plugin_id in DSH_DISABLED_PLUGINS:
            lines.append(f"- id: {plugin_id}\n  disabled: true")
        if not web_enabled:
            lines.append("- id: tool-web\n  disabled: true")
        lines.append(f"- id: agent-default-model\n  config:\n    provider: deepseek-official\n    model: {json.dumps(model)}")
        lines.append(f"- id: acp\n  config:\n    provider: deepseek-official\n    model: {json.dumps(model)}")
        if instructions:
            lines.append(f"- id: system-prompt\n  config:\n    personaPrefix: {json.dumps(instructions, ensure_ascii=False)}")
        patch_path = self.workdir / "dsh-chat-patch.yaml"
        patch_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        return patch_path

    def rpc(self, method, params, deadline, cancelled=None, notice=lambda _: None):
        self.sequence += 1
        request = self.sequence
        self.worker.send({"jsonrpc": "2.0", "id": request, "method": method, "params": params})
        while True:
            raw_line = self.worker.read(deadline, cancelled)
            if not raw_line.strip().startswith("{"):
                continue
            message = json.loads(raw_line)
            if message.get("id") == request and "method" not in message:
                if "error" in message:
                    err = message["error"]
                    detail = err.get("message") if isinstance(err, dict) else str(err)
                    raise RuntimeError(detail or "dsh 请求失败。")
                return message.get("result", {})
            self._handle_incoming(message, notice)

    def _handle_incoming(self, message, receive):
        if "method" in message and "id" in message:
            # Deny interactive permission requests for non-chat actions
            self.worker.send({
                "jsonrpc": "2.0",
                "id": message["id"],
                "error": {"code": -32601, "message": "Unavailable in character chat"},
            })
        elif "method" in message:
            receive(message)

    def prepare(self, config, instructions="", cancelled=None):
        sig = (normalize_dsh_model(config.get("model")), bool(config.get("webSearchEnabled", True)), instructions)
        if self.worker and self.worker.process.poll() is None and self.patch_signature == sig:
            return
        self.close()
        patch_path = self._write_patch(instructions, config)
        command = [*dsh_command(config.get("executable", "")), "--profile", "acp", "--patch", str(patch_path)]
        self.worker = LineProcess(command, self.workdir, env=self._build_env(config))
        try:
            self.rpc("initialize", {
                "protocolVersion": 1,
                "clientInfo": {"name": "zzz_ellen_desktop_pet", "version": "0.1.0"},
            }, time.monotonic() + 30, cancelled)
            self.patch_signature = sig
        except Exception:
            self.close()
            raise

    def session(self, config, instructions, resume, cancelled):
        self.prepare(config, instructions, cancelled)
        if resume and resume == self.session_id:
            return resume, True
        if resume:
            try:
                result = self.rpc("session/resume", {
                    "sessionId": resume, "cwd": str(self.workdir), "mcpServers": [],
                }, time.monotonic() + 25, cancelled)
                self.session_id = result.get("sessionId") or resume
                return self.session_id, True
            except Cancelled:
                raise
            except (RuntimeError, TimeoutError, KeyError):
                pass
        result = self.rpc("session/new", {
            "cwd": str(self.workdir), "mcpServers": [],
        }, time.monotonic() + 25, cancelled)
        self.session_id = result["sessionId"]
        return self.session_id, False

    def reply(self, request, options, cancelled, update):
        if cancelled.is_set():
            raise Cancelled()
        sid, resumed = self.session(options, request.instructions, request.session_id, cancelled)
        prompt = request.context
        if request.messages and not resumed:
            prompt += "[此前已完成的对话]\n" + json.dumps(request.messages, ensure_ascii=False) + "\n"
        prompt += "[本轮用户消息]\n" + request.query

        raw = ""

        def receive(message):
            nonlocal raw
            if message.get("method") != "session/update":
                return
            params = message.get("params") or {}
            if params.get("sessionId") not in (None, sid):
                return
            upd = params.get("update") or {}
            if upd.get("sessionUpdate") == "agent_message_chunk":
                content = upd.get("content") or {}
                if content.get("type") == "text" and content.get("text"):
                    raw += content["text"]
                    update(raw)

        deadline = time.monotonic() + max(15, int(options.get("timeoutSeconds", 120)))
        try:
            result = self.rpc("session/prompt", {
                "sessionId": sid,
                "prompt": [{"type": "text", "text": prompt}],
            }, deadline, cancelled, receive)
            if result.get("stopReason") not in ("end_turn", None) and not raw.strip():
                raise RuntimeError(f"dsh 未完成本轮回复（{result.get('stopReason')}）。")
            if not raw.strip():
                raise RuntimeError("dsh 未返回台词。")
            return ChatReply(raw, sid)
        except Exception:
            if self.worker and self.worker.process.poll() is None:
                try:
                    self.worker.send({"jsonrpc": "2.0", "method": "session/cancel", "params": {"sessionId": sid}})
                except Exception:
                    pass
            self.close()
            raise


BACKENDS = {"dsh": Dsh, "codex": Codex}

"""Base contract, process transport, and executable discovery helpers for Agent adapters."""

from __future__ import annotations

from dataclasses import asdict, dataclass
import json
import os
from pathlib import Path
import queue
import shutil
import subprocess
import sys
import threading
import time
from typing import Any, Callable


class Cancelled(Exception):
    pass


@dataclass(frozen=True)
class Capabilities:
    steer: bool = False
    approval: bool = False
    workspace: bool = False
    mcp: bool = False
    openUrlTemplate: str = ""
    listRemote: bool = False

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


class LineProcess:
    """Subprocess wrapper reading UTF-8 lines asynchronously from stdout/stderr."""

    def __init__(self, command: list[Any], cwd: Path | str, env: dict[str, str] | None = None):
        self.process = subprocess.Popen(
            [str(item) for item in command],
            cwd=str(cwd),
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        self.lines: queue.Queue[str | None] = queue.Queue()
        self.error = ""
        self._write_lock = threading.Lock()
        threading.Thread(target=self._read_stdout, daemon=True).start()
        threading.Thread(target=self._read_stderr, daemon=True).start()

    @property
    def pid(self) -> int:
        return int(self.process.pid)

    def alive(self) -> bool:
        return self.process.poll() is None

    def _read_stdout(self) -> None:
        assert self.process.stdout is not None
        try:
            for line in self.process.stdout:
                self.lines.put(line.rstrip("\r\n"))
        finally:
            self.lines.put(None)

    def _read_stderr(self) -> None:
        assert self.process.stderr is not None
        for line in self.process.stderr:
            self.error = (self.error + line)[-4000:]

    def send(self, data: dict[str, Any]) -> None:
        assert self.process.stdin is not None
        encoded = json.dumps(data, ensure_ascii=False, separators=(",", ":")) + "\n"
        with self._write_lock:
            self.process.stdin.write(encoded)
            self.process.stdin.flush()

    def read(self, deadline: float, cancelled: threading.Event | None = None) -> str:
        while time.monotonic() < deadline:
            if cancelled is not None and cancelled.is_set():
                raise Cancelled()
            try:
                line = self.lines.get(timeout=min(0.1, max(0.0, deadline - time.monotonic())))
            except queue.Empty:
                continue
            if line is None:
                raise RuntimeError(self.error.strip() or "后台服务已退出。")
            return line
        raise TimeoutError("后台服务响应超时。")

    def close(self) -> None:
        if self.process.poll() is None:
            try:
                if self.process.stdin:
                    self.process.stdin.close()
            except Exception:
                pass
            try:
                self.process.kill()
                self.process.wait(timeout=3)
            except Exception:
                pass


def codex_executable(setting: str = "") -> Path:
    if setting:
        return Path(setting)
    npm = Path(os.environ.get("APPDATA", "")) / (
        "npm/node_modules/@openai/codex/node_modules/@openai/codex-win32-x64/vendor/x86_64-pc-windows-msvc/bin/codex.exe"
    )
    if npm.is_file():
        return npm
    found = shutil.which("codex.exe") or shutil.which("codex")
    return Path(found) if found else Path("codex.exe")


DSH_LAUNCHERS = ("dsh", "dsh.cmd", "dsh.exe")
_DSH_NPM_BIN = Path("node_modules/@deepseek-ai/dsh/lib/bin.js")


def _dsh_search_path() -> str:
    path = os.environ.get("PATH", "")
    if sys.platform != "win32":
        return path

    import winreg

    # Explorer may have started before Node.js or npm updated PATH.
    entries = [path]
    for hive, key in (
        (winreg.HKEY_LOCAL_MACHINE, r"SYSTEM\CurrentControlSet\Control\Session Manager\Environment"),
        (winreg.HKEY_CURRENT_USER, "Environment"),
    ):
        try:
            with winreg.OpenKey(hive, key) as env_key:
                value, kind = winreg.QueryValueEx(env_key, "Path")
                if kind == winreg.REG_EXPAND_SZ:
                    value = winreg.ExpandEnvironmentStrings(value)
                if isinstance(value, str) and value:
                    entries.append(value)
        except OSError:
            continue
    return os.pathsep.join(entry for entry in entries if entry)


def _dsh_node(search_path: str, prefix: Path | None = None) -> str | Path:
    if prefix is not None and (local_node := prefix / "node.exe").is_file():
        return local_node
    if node := shutil.which("node", path=search_path):
        return node
    raise RuntimeError("未找到 Node.js。请安装 Node.js 并将 node.exe 所在目录加入 PATH。")


def dsh_command(setting: str = "") -> list[Any]:
    search_path = _dsh_search_path()
    if setting:
        exe = Path(setting)
        if exe.suffix.lower() in (".js", ".mjs"):
            if not exe.is_file():
                raise RuntimeError(f"找不到 DSH 脚本：{exe}")
            return [_dsh_node(search_path), exe]
        if setting.lower() not in DSH_LAUNCHERS:
            if exe.suffix.lower() == ".cmd" and (script := exe.parent / _DSH_NPM_BIN).is_file():
                return [_dsh_node(search_path, exe.parent), script]
            return [exe]

    if sys.platform != "win32":
        if launcher := shutil.which("dsh", path=search_path):
            return [launcher]
    else:
        launcher = shutil.which("dsh.exe", path=search_path) or shutil.which("dsh.cmd", path=search_path)
        if launcher and Path(launcher).suffix.lower() == ".exe":
            return [launcher]

        prefixes = []
        if prefix := os.environ.get("NPM_CONFIG_PREFIX"):
            prefixes.append(Path(prefix))
        if launcher:
            prefixes.append(Path(launcher).parent)
        if appdata := os.environ.get("APPDATA"):
            prefixes.append(Path(appdata) / "npm")
        for prefix in prefixes:
            if (script := prefix / _DSH_NPM_BIN).is_file():
                return [_dsh_node(search_path, prefix), script]
        if launcher:
            return [launcher]

    raise RuntimeError("未找到 dsh。请运行 npm install -g @deepseek-ai/dsh，或在后端配置中手动指定启动命令。")


def dsh_acp_args(args: list[str]) -> list[str]:
    if args[:1] == ["web"] or any(
        arg == "--profile=web" or (arg == "--profile" and args[index + 1:index + 2] == ["web"])
        for index, arg in enumerate(args)
    ):
        raise RuntimeError("dsh web 启动浏览器服务。请将 ACP 启动命令改为 dsh --profile acp。")
    return args or ["--profile", "acp"]


def agy_command(setting: str = "") -> list[Any]:
    if setting:
        return [Path(setting)]
    local_exe = Path(os.environ.get("LOCALAPPDATA", "")) / "agy/bin/agy.exe"
    if local_exe.is_file():
        return [local_exe]
    if found := (shutil.which("agy.exe") or shutil.which("agy")):
        return [Path(found)]
    raise RuntimeError("未找到 Antigravity CLI (agy)，请确认已安装 agy。")


def windows_credential(target: str) -> str:
    if sys.platform != "win32":
        return ""
    import ctypes
    from ctypes import wintypes

    class Credential(ctypes.Structure):
        _fields_ = [
            ("flags", wintypes.DWORD),
            ("type", wintypes.DWORD),
            ("target", wintypes.LPWSTR),
            ("comment", wintypes.LPWSTR),
            ("written", wintypes.FILETIME),
            ("size", wintypes.DWORD),
            ("blob", ctypes.c_void_p),
            ("persist", wintypes.DWORD),
            ("attributes_count", wintypes.DWORD),
            ("attributes", ctypes.c_void_p),
            ("alias", wintypes.LPWSTR),
            ("username", wintypes.LPWSTR),
        ]

    advapi = ctypes.WinDLL("Advapi32", use_last_error=True)
    advapi.CredReadW.argtypes = (
        wintypes.LPCWSTR,
        wintypes.DWORD,
        wintypes.DWORD,
        ctypes.POINTER(ctypes.POINTER(Credential)),
    )
    advapi.CredReadW.restype = wintypes.BOOL
    advapi.CredFree.argtypes = (ctypes.c_void_p,)
    advapi.CredFree.restype = None
    result = ctypes.POINTER(Credential)()
    if not advapi.CredReadW(target, 1, 0, ctypes.byref(result)):
        if ctypes.get_last_error() == 1168:
            return ""
        raise RuntimeError(f"无法读取 Windows 凭据：{target}")
    try:
        secret = ctypes.string_at(result.contents.blob, result.contents.size)
        return secret.decode("utf-16-le").rstrip("\0")
    finally:
        advapi.CredFree(result)


class AgentAdapter:
    """Abstract base for pluggable Agent adapters hosted by agent_bridge.py."""

    def __init__(
        self,
        agent_id: str,
        config: dict[str, Any],
        native_dir: Path,
        emit_event: Callable[[str, dict[str, Any]], None],
        mcp_script: Path | None = None,
        runtime_json: Path | None = None,
    ):
        self.agent_id = agent_id
        self.config = config
        self.native_dir = native_dir
        self.emit_event = emit_event
        self.mcp_script = mcp_script
        self.runtime_json = runtime_json

    @property
    def label(self) -> str:
        return str(self.config.get("label") or self.agent_id)

    @property
    def capabilities(self) -> Capabilities:
        return Capabilities(openUrlTemplate=str(self.config.get("openUrlTemplate") or ""))

    def open_url(self, external_id: str) -> str:
        template = self.capabilities.openUrlTemplate
        if not template or not external_id:
            return ""
        return template.replace("{externalId}", external_id)

    def start_or_resume_turn(
        self,
        session_id: str,
        prompt: str,
        workspace: Path,
        mode: str,
        instructions: str,
        context_prefix: str,
        external_id: str | None = None,
        spoken: bool = False,
    ) -> None:
        raise NotImplementedError

    def steer(self, session_id: str, prompt: str, context_prefix: str = "") -> None:
        raise RuntimeError(f"{self.label} 不支持运行中追加消息。")

    def interrupt(self, session_id: str) -> None:
        raise NotImplementedError

    def resolve_approval(self, session_id: str, request_id: Any, decision: str) -> None:
        raise RuntimeError(f"{self.label} 不支持交互式审批。")

    def list_remote(self, limit: int = 20) -> list[dict[str, Any]]:
        return []

    def probe_options(self) -> dict[str, Any]:
        return {"models": [], "efforts": []}

    def process_pid(self) -> int | None:
        return None

    def close(self) -> None:
        pass

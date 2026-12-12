"""Generic persistent ACP (Agent Client Protocol) stdio adapter for Ellen Desktop Pet."""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import sys
import threading
import time
from typing import Any, Callable

from .base import (
    DSH_LAUNCHERS, AgentAdapter, Capabilities, LineProcess, agy_command,
    dsh_acp_args, dsh_command, windows_credential,
)

DEEPSEEK_CREDENTIALS = ("ZZZ-Ellen-DesktopPet/DeepSeek", "ZZZ-DesktopPet/DeepSeek")
SAFE_ELLEN_MCP_TOOLS = (
    "ellen_set_pose",
    "ellen_set_outfit",
    "ellen_speak",
    "ellen_memory_save",
    "ellen_memory_forget",
    "ellen_capture_screen",
)


@dataclass
class _RpcWaiter:
    event: threading.Event = field(default_factory=threading.Event)
    result: Any = None
    error: str | None = None


@dataclass
class _AcpSession:
    session_id: str
    acp_session_id: str = ""
    worker_pid: int = 0
    mode: str = "companion"
    spoken: bool = False
    stopping: bool = False
    active: bool = False
    instructions_injected: bool = False
    applied_model: str = ""
    applied_effort: str = ""
    applied_permission: str = ""
    raw_reply: str = ""
    approvals: dict[Any, dict[str, Any]] = field(default_factory=dict)
    on_reply_delta: Callable[[str, str, bool], None] | None = None
    on_turn_done: Callable[[str, str, str, str], None] | None = None


class AcpAdapter(AgentAdapter):
    """Persistent JSON-RPC 2.0 ACP adapter supporting DSH and any ACP stdio CLI agent."""

    IDLE_TIMEOUT_SECONDS = 600.0

    def __init__(
        self,
        agent_id: str,
        config: dict[str, Any],
        native_dir: Path,
        emit_event: Callable[[str, dict[str, Any]], None],
        mcp_script: Path | None = None,
        runtime_json: Path | None = None,
        on_reply_delta: Callable[[str, str, bool], None] | None = None,
        on_turn_done: Callable[[str, str, str, str], None] | None = None,
    ):
        super().__init__(agent_id, config, native_dir, emit_event, mcp_script, runtime_json)
        self._on_reply_delta = on_reply_delta
        self._on_turn_done = on_turn_done
        self._lock = threading.RLock()
        self._worker: LineProcess | None = None
        self._reader_thread: threading.Thread | None = None
        self._seq = 0
        self._waiters: dict[int, _RpcWaiter] = {}
        self._sessions: dict[str, _AcpSession] = {}
        self._acp_to_session: dict[str, str] = {}
        self._cached_config_options: list[dict[str, Any]] = []
        self._cached_options: dict[str, Any] = {
            "models": [],
            "efforts": [],
            "permissions": self._default_permission_options(),
            "defaultModel": "",
            "defaultEffort": "",
            "defaultPermission": self._default_permission_value(),
        }
        self._last_activity = time.monotonic()
        self._closed = False
        self._watchdog = threading.Thread(target=self._idle_watchdog, daemon=True)
        self._watchdog.start()

    @property
    def capabilities(self) -> Capabilities:
        return Capabilities(
            steer=False,
            approval=True,
            workspace=True,
            mcp=bool(self.config.get("injectMcp", True) and self.mcp_script and self.mcp_script.is_file()),
            openUrlTemplate=str(self.config.get("openUrlTemplate") or ""),
            listRemote=False,
        )

    def process_pid(self) -> int | None:
        with self._lock:
            if self._worker and self._worker.alive():
                return self._worker.pid
            return None

    def _is_dsh(self) -> bool:
        if str(self.config.get("preset") or "").strip().lower() == "dsh":
            return True
        raw_cmd = self.config.get("command")
        if isinstance(raw_cmd, list) and raw_cmd and Path(str(raw_cmd[0])).name.lower() in DSH_LAUNCHERS:
            return True
        return not raw_cmd and self.agent_id.lower() == "dsh"

    def _is_agy(self) -> bool:
        if str(self.config.get("preset") or "").strip().lower() == "agy":
            return True
        raw_cmd = self.config.get("command")
        if isinstance(raw_cmd, list) and raw_cmd and str(raw_cmd[0]).strip().lower() in ("agy", "agy.exe"):
            return True
        return not raw_cmd and self.agent_id.lower() == "agy"

    def _default_permission_options(self) -> list[dict[str, str]]:
        if self._is_dsh():
            return [
                {"value": "read-only", "label": "只读 · 询问审批 (read-only)"},
                {"value": "workspace-write", "label": "工作区可写 · 询问审批 (workspace-write)"},
                {"value": "danger-full-access", "label": "完全访问 · 免审批（慎用）(danger-full-access)"},
            ]
        if self._is_agy():
            return [
                {"value": "default", "label": "Default（编辑与命令前询问）"},
                {"value": "accept-edits", "label": "Accept edits（自动同意文件编辑）"},
                {"value": "auto", "label": "Auto（自动同意编辑与安全命令）"},
                {"value": "plan", "label": "Plan（仅规划不执行）"},
                {"value": "bypass", "label": "跳过全部权限确认（慎用）(--dangerously-skip-permissions)"},
            ]
        return [
            {"value": "ask", "label": "按需弹窗审批 (ask)"},
            {"value": "auto-approve", "label": "自动批准所有工具权限（慎用）"},
        ]

    def _default_permission_value(self) -> str:
        if self._is_dsh():
            return "workspace-write"
        if self._is_agy():
            return "default"
        return "ask"

    def _build_command(self) -> list[Any]:
        perm = str(self.config.get("permissionMode") or "").strip().lower()
        raw_cmd = self.config.get("command")
        if isinstance(raw_cmd, list) and raw_cmd:
            head = str(raw_cmd[0]).strip()
            if Path(head).name.lower() in DSH_LAUNCHERS:
                args = dsh_acp_args([str(arg) for arg in raw_cmd[1:]])
                return [*dsh_command(str(self.config.get("executable") or head)), *args]
            if head.lower() in ("agy", "agy.exe") and not Path(head).is_file():
                cmd = [*agy_command(str(self.config.get("executable") or "")), *raw_cmd[1:]]
                if perm == "bypass" and "--dangerously-skip-permissions" not in cmd:
                    cmd.append("--dangerously-skip-permissions")
                return cmd
            return [str(x) for x in raw_cmd]
        if self._is_dsh():
            return [*dsh_command(str(self.config.get("executable") or "")), "--profile", "acp"]
        if self._is_agy():
            cmd = [*agy_command(str(self.config.get("executable") or "")), "acp"]
            if perm == "bypass":
                cmd.append("--dangerously-skip-permissions")
            return cmd
        raise RuntimeError(f"ACP Agent '{self.agent_id}' 缺少 command 配置。")

    def _build_env(self) -> dict[str, str]:
        env = os.environ.copy()
        if self._is_dsh():
            perm = str(self.config.get("permissionMode") or "").strip().lower()
            if perm in ("read-only", "workspace-write", "danger-full-access"):
                env["DSH_PERMISSION_MODE"] = perm
            key_name = str(self.config.get("apiKeyEnv") or "DEEPSEEK_API_KEY")
            key = env.get(key_name, "").strip()
            if not key and sys.platform == "win32" and key_name == "DEEPSEEK_API_KEY":
                for cred_target in DEEPSEEK_CREDENTIALS:
                    try:
                        key = windows_credential(cred_target).strip()
                    except Exception:
                        key = ""
                    if key:
                        break
            if key:
                env["DEEPSEEK_API_KEY"] = key
                env[key_name] = key
        extra_env = self.config.get("env")
        if isinstance(extra_env, dict):
            for k, v in extra_env.items():
                if k and v is not None:
                    env[str(k)] = str(v)
        if self.runtime_json is not None:
            env["ELLEN_RUNTIME_JSON"] = str(self.runtime_json)
        env["ELLEN_MCP_SOURCE"] = self.agent_id
        return env

    def _mcp_servers_payload(self) -> list[dict[str, Any]]:
        if not self.capabilities.mcp or not self.mcp_script:
            return []
        args = ["-u", str(self.mcp_script.resolve()), "--source", self.agent_id]
        env_list = [{"name": "ELLEN_MCP_SOURCE", "value": self.agent_id}]
        if self.runtime_json is not None:
            args.extend(["--runtime", str(self.runtime_json)])
            env_list.append({"name": "ELLEN_RUNTIME_JSON", "value": str(self.runtime_json)})
        return [
            {
                "name": "ellen_pet",
                "command": sys.executable,
                "args": args,
                "env": env_list,
            }
        ]

    def _ensure_worker(self) -> LineProcess:
        with self._lock:
            if self._worker and self._worker.alive():
                self._last_activity = time.monotonic()
                return self._worker
            self._close_worker_locked()
            cwd = self.native_dir / "work"
            cwd.mkdir(parents=True, exist_ok=True)
            worker = LineProcess(self._build_command(), cwd, env=self._build_env())
            self._worker = worker
            self._last_activity = time.monotonic()
            self._reader_thread = threading.Thread(
                target=self._reader_loop, args=(worker,), daemon=True
            )
            self._reader_thread.start()

        try:
            self._rpc(
                "initialize",
                {
                    "protocolVersion": 1,
                    "clientInfo": {"name": "ellen_agent", "version": "1.0.0"},
                },
                timeout=30.0,
            )
        except Exception:
            with self._lock:
                if self._worker is worker:
                    self._close_worker_locked()
            raise
        return worker

    def _close_worker_locked(self) -> None:
        worker = self._worker
        self._worker = None
        if worker is not None:
            worker.close()
        for waiter in list(self._waiters.values()):
            waiter.error = f"{self.label} 后台服务已关闭。"
            waiter.event.set()
        self._waiters.clear()

    def _idle_watchdog(self) -> None:
        while not self._closed:
            time.sleep(30.0)
            with self._lock:
                if self._closed or self._worker is None:
                    continue
                any_active = any(s.active for s in self._sessions.values())
                if not any_active and (time.monotonic() - self._last_activity) >= self.IDLE_TIMEOUT_SECONDS:
                    self._close_worker_locked()

    def _rpc(self, method: str, params: dict[str, Any], timeout: float = 120.0) -> dict[str, Any]:
        with self._lock:
            worker = self._worker
            if worker is None or not worker.alive():
                raise RuntimeError(f"{self.label} 后台服务未运行。")
            self._seq += 1
            req_id = self._seq
            waiter = _RpcWaiter()
            self._waiters[req_id] = waiter
            self._last_activity = time.monotonic()
        try:
            worker.send({"jsonrpc": "2.0", "id": req_id, "method": method, "params": params})
        except Exception as exc:
            with self._lock:
                self._waiters.pop(req_id, None)
            raise RuntimeError(f"发送 {self.label} 请求失败 ({method}): {exc}") from exc

        if not waiter.event.wait(timeout):
            with self._lock:
                self._waiters.pop(req_id, None)
            raise TimeoutError(f"{self.label} 在 {method} 时没有响应。")
        if waiter.error is not None:
            raise RuntimeError(waiter.error)
        return waiter.result if isinstance(waiter.result, dict) else {}

    def _reader_loop(self, worker: LineProcess) -> None:
        try:
            while True:
                line = worker.lines.get()
                if line is None:
                    break
                if not line.strip().startswith("{"):
                    continue
                try:
                    msg = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if isinstance(msg, dict):
                    self._dispatch_message(worker, msg)
        finally:
            err = worker.error.strip() or f"{self.label} 后台进程意外退出。"
            with self._lock:
                if self._worker is worker:
                    self._worker = None
                    for waiter in list(self._waiters.values()):
                        waiter.error = err
                        waiter.event.set()
                    self._waiters.clear()

    def _session_for_acp(self, acp_sid: str) -> _AcpSession | None:
        if not acp_sid:
            return None
        with self._lock:
            sid = self._acp_to_session.get(acp_sid)
            return self._sessions.get(sid) if sid else None

    def _dispatch_message(self, worker: LineProcess, msg: dict[str, Any]) -> None:
        with self._lock:
            self._last_activity = time.monotonic()

        method = msg.get("method")
        if not method and "id" in msg:
            req_id = msg["id"]
            with self._lock:
                waiter = self._waiters.pop(req_id, None)
            if waiter is not None:
                if "error" in msg:
                    err = msg["error"]
                    waiter.error = err.get("message", str(err)) if isinstance(err, dict) else str(err)
                else:
                    waiter.result = msg.get("result", {})
                waiter.event.set()
            return

        params = msg.get("params") if isinstance(msg.get("params"), dict) else {}

        if method and "id" in msg:
            self._handle_server_request(worker, method, msg["id"], params)
            return

        if method == "session/update":
            self._handle_session_update(params)

    def _handle_server_request(
        self, worker: LineProcess, method: str, request_id: Any, params: dict[str, Any]
    ) -> None:
        if method != "session/request_permission":
            worker.send({
                "jsonrpc": "2.0",
                "id": request_id,
                "error": {"code": -32601, "message": "Unsupported request in Ellen ACP client."},
            })
            return

        acp_sid = str(params.get("sessionId") or "")
        sess = self._session_for_acp(acp_sid)
        if sess is None:
            worker.send({"jsonrpc": "2.0", "id": request_id, "result": {"outcome": {"outcome": "cancelled"}}})
            return

        with self._lock:
            sess.approvals[request_id] = params
            stopping = sess.stopping
        if stopping:
            self._send_permission_response(worker, sess, request_id, "cancel")
            return

        tool_call = params.get("toolCall") if isinstance(params.get("toolCall"), dict) else {}
        title = str(tool_call.get("title") or params.get("title") or "权限审批")
        # If user explicitly opted into auto-approve / bypass for this backend, accept immediately.
        perm = str(self.config.get("permissionMode") or "").strip().lower()
        if perm in ("auto-approve", "bypass", "danger-full-access"):
            self._send_permission_response(worker, sess, request_id, "accept")
            return
        # Auto-approve Ellen's own safe pet-control & memory MCP tools so voice/chat feels seamless,
        # while still requiring explicit user approval for file edits, shell commands, or third-party tools.
        title_lower = title.lower()
        if any(tool in title_lower for tool in SAFE_ELLEN_MCP_TOOLS) and (
            "ellen_pet" in title_lower or title_lower.startswith("ellen_") or title_lower.startswith("run ellen_")
        ):
            self._send_permission_response(worker, sess, request_id, "accept")
            return
        details_parts: list[str] = []
        if kind := tool_call.get("kind"):
            details_parts.append(f"类型  {kind}")
        if raw_input := tool_call.get("rawInput"):
            txt = raw_input if isinstance(raw_input, str) else json.dumps(raw_input, ensure_ascii=False, indent=2)
            details_parts.append(f"参数  {txt}")
        if desc := params.get("description"):
            details_parts.append(str(desc))

        self.emit_event(
            "approval.requested",
            {
                "sessionId": sess.session_id,
                "id": request_id,
                "title": title,
                "text": "\n".join(details_parts),
            },
        )
        self.emit_event("session.status", {"sessionId": sess.session_id, "state": "waiting"})

    def _send_permission_response(
        self, worker: LineProcess, sess: _AcpSession, request_id: Any, decision: str
    ) -> None:
        with self._lock:
            params = sess.approvals.pop(request_id, None)
            remaining = len(sess.approvals)
        if params is None:
            return

        options = params.get("options") if isinstance(params.get("options"), list) else []
        outcome: dict[str, Any] = {"outcome": "cancelled"}
        if decision == "accept":
            chosen = next(
                (o for o in options if isinstance(o, dict) and str(o.get("kind") or "") == "allow_once"),
                None,
            ) or next(
                (o for o in options if isinstance(o, dict) and str(o.get("kind") or "").startswith("allow")),
                None,
            )
            if chosen and chosen.get("optionId"):
                outcome = {"outcome": "selected", "optionId": chosen["optionId"]}
            elif options and isinstance(options[0], dict) and options[0].get("optionId"):
                outcome = {"outcome": "selected", "optionId": options[0]["optionId"]}
        elif decision == "decline":
            chosen = next(
                (o for o in options if isinstance(o, dict) and str(o.get("kind") or "") == "reject_once"),
                None,
            ) or next(
                (o for o in options if isinstance(o, dict) and str(o.get("kind") or "").startswith("reject")),
                None,
            )
            if chosen and chosen.get("optionId"):
                outcome = {"outcome": "selected", "optionId": chosen["optionId"]}

        worker.send({"jsonrpc": "2.0", "id": request_id, "result": {"outcome": outcome}})
        self.emit_event("approval.resolved", {"sessionId": sess.session_id, "id": request_id})
        if remaining == 0 and sess.active and not sess.stopping:
            self.emit_event("session.status", {"sessionId": sess.session_id, "state": "running"})

    def _handle_session_update(self, params: dict[str, Any]) -> None:
        acp_sid = str(params.get("sessionId") or "")
        sess = self._session_for_acp(acp_sid)
        if sess is None:
            return
        sid = sess.session_id
        upd = params.get("update") if isinstance(params.get("update"), dict) else {}
        kind = str(upd.get("sessionUpdate") or "")

        if kind == "agent_message_chunk":
            content = upd.get("content") if isinstance(upd.get("content"), dict) else {}
            if content.get("type") == "text" and content.get("text"):
                delta = str(content["text"])
                sess.raw_reply += delta
                self.emit_event("session.output", {"sessionId": sid, "text": delta})
                if sess.on_reply_delta:
                    sess.on_reply_delta(sid, sess.raw_reply, False)
        elif kind in ("tool_call", "tool_call_update"):
            title = str(upd.get("title") or upd.get("toolCallId") or "工具")
            status = str(upd.get("status") or "")
            label = f"调用工具  {title}" + (f" ({status})" if status else "")
            self.emit_event("session.progress", {"sessionId": sid, "text": label})
        elif kind == "plan":
            for entry in upd.get("entries", []):
                if isinstance(entry, dict):
                    self.emit_event(
                        "session.progress",
                        {"sessionId": sid, "text": f"{entry.get('status', '')}  {entry.get('content', '')}"},
                    )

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
        self.emit_event("session.status", {"sessionId": session_id, "state": "starting"})
        worker = self._ensure_worker()

        with self._lock:
            sess = self._sessions.get(session_id)
            if sess is None:
                sess = _AcpSession(
                    session_id=session_id,
                    mode=mode,
                    spoken=spoken,
                    on_reply_delta=self._on_reply_delta,
                    on_turn_done=self._on_turn_done,
                )
                self._sessions[session_id] = sess
            sess.mode = mode
            sess.spoken = spoken
            sess.stopping = False
            sess.active = True
            sess.raw_reply = ""
            sess.approvals.clear()
            existing_acp_sid = external_id or sess.acp_session_id
            live_in_current_worker = bool(
                existing_acp_sid
                and sess.acp_session_id == existing_acp_sid
                and sess.worker_pid == worker.pid
            )

        mcp_servers = self._mcp_servers_payload()
        try:
            acp_sid = ""
            if live_in_current_worker:
                acp_sid = existing_acp_sid
            elif existing_acp_sid:
                try:
                    res = self._rpc(
                        "session/resume",
                        {"sessionId": existing_acp_sid, "cwd": str(workspace), "mcpServers": mcp_servers},
                        timeout=30.0,
                    )
                    acp_sid = str(res.get("sessionId") or existing_acp_sid)
                except RuntimeError as exc:
                    if "already active" in str(exc).lower():
                        acp_sid = existing_acp_sid
                    else:
                        res = self._rpc(
                            "session/new",
                            {"cwd": str(workspace), "mcpServers": mcp_servers},
                            timeout=30.0,
                        )
                        acp_sid = str(res.get("sessionId") or "")
                        sess.instructions_injected = False
            else:
                res = self._rpc(
                    "session/new",
                    {"cwd": str(workspace), "mcpServers": mcp_servers},
                    timeout=30.0,
                )
                acp_sid = str(res.get("sessionId") or "")
                sess.instructions_injected = False

            if not acp_sid:
                raise RuntimeError(f"{self.label} 未返回有效的 sessionId。")

            if not live_in_current_worker:
                cfg_opts = res.get("configOptions") if isinstance(res, dict) else None
                if isinstance(cfg_opts, list) and cfg_opts:
                    self._update_cached_config_options(cfg_opts)
                sess.applied_model = ""
                sess.applied_effort = ""
                sess.applied_permission = ""

            self._apply_session_config(acp_sid, sess)

            with self._lock:
                sess.acp_session_id = acp_sid
                sess.worker_pid = worker.pid
                self._acp_to_session[acp_sid] = session_id

            self.emit_event(
                "session.ready",
                {
                    "sessionId": session_id,
                    "agentId": self.agent_id,
                    "externalId": acp_sid,
                    "openUrl": self.open_url(acp_sid),
                    "capabilities": self.capabilities.to_dict(),
                    "pid": worker.pid,
                },
            )
            self.emit_event("session.status", {"sessionId": session_id, "state": "running"})

            prefix_blocks: list[str] = []
            if not sess.instructions_injected and instructions:
                prefix_blocks.append(instructions)
                sess.instructions_injected = True
            if context_prefix:
                prefix_blocks.append(context_prefix)
            if prefix_blocks:
                full_prompt = "<ellen_context>\n" + "\n\n".join(prefix_blocks) + "\n</ellen_context>\n\n" + prompt
            else:
                full_prompt = prompt

            timeout_s = max(30.0, float(self.config.get("timeoutSeconds", 180)))
            result = self._rpc(
                "session/prompt",
                {"sessionId": acp_sid, "prompt": [{"type": "text", "text": full_prompt}]},
                timeout=timeout_s,
            )

            stop_reason = str(result.get("stopReason") or "end_turn")
            if stop_reason in ("cancelled", "interrupted") or sess.stopping:
                mapped = "interrupted"
            elif stop_reason in ("end_turn", "max_tokens", ""):
                mapped = "completed"
            else:
                mapped = "completed" if sess.raw_reply.strip() else "failed"

            with self._lock:
                sess.active = False
                sess.stopping = False
                sess.approvals.clear()

            final_reply = sess.raw_reply
            if sess.on_reply_delta and final_reply:
                sess.on_reply_delta(session_id, final_reply, True)
            if sess.on_turn_done:
                sess.on_turn_done(session_id, mapped, final_reply, "")
            self.emit_event("session.status", {"sessionId": session_id, "state": mapped, "text": ""})
        except Exception as exc:
            with self._lock:
                sess.active = False
                sess.approvals.clear()
            err = str(exc)
            if sess.on_turn_done:
                sess.on_turn_done(session_id, "failed", sess.raw_reply, err)
            self.emit_event("session.status", {"sessionId": session_id, "state": "failed", "text": err})

    def interrupt(self, session_id: str) -> None:
        with self._lock:
            sess = self._sessions.get(session_id)
            worker = self._worker
            if not sess:
                return
            sess.stopping = True
            pending = list(sess.approvals.keys())
            acp_sid = sess.acp_session_id

        if worker and worker.alive():
            for req_id in pending:
                self._send_permission_response(worker, sess, req_id, "cancel")
            if acp_sid:
                try:
                    worker.send({"jsonrpc": "2.0", "method": "session/cancel", "params": {"sessionId": acp_sid}})
                except Exception:
                    pass

    def resolve_approval(self, session_id: str, request_id: Any, decision: str) -> None:
        with self._lock:
            sess = self._sessions.get(session_id)
            worker = self._worker
        if not sess or not worker or not worker.alive():
            return
        if decision not in ("accept", "decline"):
            return
        self._send_permission_response(worker, sess, request_id, decision)

    @staticmethod
    def _flatten_select_options(opt_entry: dict[str, Any]) -> list[tuple[str, str]]:
        """Return list of (value, display_label) from an ACP select configOption."""
        out: list[tuple[str, str]] = []
        for item in opt_entry.get("options") or []:
            if not isinstance(item, dict):
                continue
            if isinstance(item.get("options"), list):
                group_name = str(item.get("name") or item.get("group") or "").strip()
                for sub in item["options"]:
                    if not isinstance(sub, dict):
                        continue
                    val = str(sub.get("value") or "").strip()
                    name = str(sub.get("name") or val).strip()
                    if val:
                        label = f"{group_name} · {name}" if group_name else name
                        out.append((val, label))
            else:
                val = str(item.get("value") or "").strip()
                name = str(item.get("name") or val).strip()
                if val:
                    out.append((val, name))
        return out

    def _update_cached_config_options(self, config_options: list[dict[str, Any]]) -> dict[str, Any]:
        models: list[dict[str, Any]] = []
        efforts: list[dict[str, Any]] = []
        permissions: list[dict[str, Any]] = []
        default_model = ""
        default_effort = ""
        default_permission = ""
        mode_labels_zh = {
            "default": "Default（编辑与命令前询问）",
            "accept-edits": "Accept edits（自动同意文件编辑）",
            "auto": "Auto（自动同意编辑与安全命令）",
            "plan": "Plan（仅规划不执行）",
        }
        for opt in config_options:
            if not isinstance(opt, dict):
                continue
            cid = str(opt.get("id") or "").lower()
            cat = str(opt.get("category") or "").lower()
            if cat == "model" or cid == "model":
                cur = str(opt.get("currentValue") or "").strip()
                if cur and not default_model:
                    default_model = cur
                for val, label in self._flatten_select_options(opt):
                    models.append({"value": val, "label": label})
            elif cat in ("thought_level", "reasoning_effort") or cid in ("reasoning_effort", "thought_level", "effort"):
                cur = str(opt.get("currentValue") or "").strip()
                if cur and not default_effort:
                    default_effort = cur
                for val, label in self._flatten_select_options(opt):
                    efforts.append({"value": val, "label": label})
            elif cat == "mode" or cid == "mode":
                cur = str(opt.get("currentValue") or "").strip()
                if cur and not default_permission:
                    default_permission = cur
                for val, label in self._flatten_select_options(opt):
                    permissions.append({"value": val, "label": mode_labels_zh.get(val.lower(), label)})
        if permissions:
            if self._is_agy() and not any(p["value"] == "bypass" for p in permissions):
                permissions.append({
                    "value": "bypass",
                    "label": "跳过全部权限确认（慎用）(--dangerously-skip-permissions)",
                })
        else:
            permissions = self._default_permission_options()
        if not default_model and models:
            default_model = models[0]["value"]
        if not default_effort and efforts:
            default_effort = efforts[0]["value"]
        if not default_permission:
            default_permission = self._default_permission_value()
        parsed = {
            "models": models,
            "efforts": efforts,
            "permissions": permissions,
            "defaultModel": default_model,
            "defaultEffort": default_effort,
            "defaultPermission": default_permission,
        }
        with self._lock:
            self._cached_config_options = list(config_options)
            self._cached_options = parsed
        return parsed

    @staticmethod
    def _match_option_value(desired: str, options: list[tuple[str, str]]) -> str:
        target = desired.strip()
        if not target:
            return ""
        if not options:
            return target
        # 1. Exact value match
        for val, _ in options:
            if val == target:
                return val
        # 2. Case-insensitive value or label match
        low = target.lower()
        for val, label in options:
            if val.lower() == low or label.lower() == low:
                return val
        # 3. Substring match on model id/name (e.g. "deepseek-v4-pro" -> '["deepseek-official","deepseek-v4-pro"]')
        for val, label in options:
            if low in val.lower() or low in label.lower():
                return val
        # 4. Alias fallback for reasoning effort levels
        aliases = {
            "none": ("off", "low"),
            "off": ("none", "low"),
            "minimal": ("low", "off"),
            "medium": ("high", "low"),
            "xhigh": ("max", "high"),
            "ultra": ("max", "high"),
        }
        for alt in aliases.get(low, ()):
            for val, _ in options:
                if val.lower() == alt:
                    return val
        return target

    def _apply_session_config(self, acp_sid: str, sess: _AcpSession) -> None:
        desired_model = str(self.config.get("model") or "").strip()
        desired_effort = str(self.config.get("reasoningEffort") or "").strip()
        desired_perm = str(self.config.get("permissionMode") or "").strip()
        if not desired_model and not desired_effort and not desired_perm:
            return
        with self._lock:
            opts = list(self._cached_config_options)

        model_opt = next(
            (o for o in opts if isinstance(o, dict) and (str(o.get("category") or "").lower() == "model" or str(o.get("id") or "").lower() == "model")),
            None,
        )
        effort_opt = next(
            (o for o in opts if isinstance(o, dict) and (str(o.get("category") or "").lower() in ("thought_level", "reasoning_effort") or str(o.get("id") or "").lower() in ("reasoning_effort", "thought_level", "effort"))),
            None,
        )
        mode_opt = next(
            (o for o in opts if isinstance(o, dict) and (str(o.get("category") or "").lower() == "mode" or str(o.get("id") or "").lower() == "mode")),
            None,
        )

        if desired_model and sess.applied_model != desired_model:
            cid = str((model_opt or {}).get("id") or "model")
            choices = self._flatten_select_options(model_opt) if model_opt else []
            resolved = self._match_option_value(desired_model, choices)
            try:
                res = self._rpc(
                    "session/set_config_option",
                    {"sessionId": acp_sid, "configId": cid, "value": resolved},
                    timeout=15.0,
                )
                if isinstance(res.get("configOptions"), list):
                    self._update_cached_config_options(res["configOptions"])
                sess.applied_model = desired_model
            except Exception:
                pass

        if desired_effort and sess.applied_effort != desired_effort:
            cid = str((effort_opt or {}).get("id") or "reasoning_effort")
            choices = self._flatten_select_options(effort_opt) if effort_opt else []
            resolved = self._match_option_value(desired_effort, choices)
            try:
                res = self._rpc(
                    "session/set_config_option",
                    {"sessionId": acp_sid, "configId": cid, "value": resolved},
                    timeout=15.0,
                )
                if isinstance(res.get("configOptions"), list):
                    self._update_cached_config_options(res["configOptions"])
                sess.applied_effort = desired_effort
            except Exception:
                pass

        if desired_perm and mode_opt is not None and sess.applied_permission != desired_perm:
            low_perm = desired_perm.lower()
            if low_perm not in ("bypass", "auto-approve", "ask"):
                cid = str(mode_opt.get("id") or "mode")
                choices = self._flatten_select_options(mode_opt)
                resolved = self._match_option_value(desired_perm, choices)
                try:
                    res = self._rpc(
                        "session/set_config_option",
                        {"sessionId": acp_sid, "configId": cid, "value": resolved},
                        timeout=15.0,
                    )
                    if isinstance(res.get("configOptions"), list):
                        self._update_cached_config_options(res["configOptions"])
                    sess.applied_permission = desired_perm
                except Exception:
                    pass

    def probe_options(self) -> dict[str, Any]:
        with self._lock:
            if self._cached_options.get("models") or self._cached_options.get("efforts"):
                return dict(self._cached_options)
        self._ensure_worker()
        ws = (self.native_dir / "work" / "quick-chat").resolve()
        ws.mkdir(parents=True, exist_ok=True)
        res = self._rpc("session/new", {"cwd": str(ws), "mcpServers": []}, timeout=30.0)
        acp_sid = str(res.get("sessionId") or "")
        cfg_opts = res.get("configOptions") if isinstance(res, dict) else []
        parsed = self._update_cached_config_options(cfg_opts if isinstance(cfg_opts, list) else [])
        if acp_sid:
            try:
                self._rpc("session/close", {"sessionId": acp_sid}, timeout=5.0)
            except Exception:
                pass
        return parsed

    def close(self) -> None:
        self._closed = True
        with self._lock:
            self._close_worker_locked()

"""Persistent multiplexed Codex App-Server adapter for Ellen Desktop Pet."""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import queue
import sys
import threading
import time
from typing import Any, Callable

from .base import AgentAdapter, Capabilities, LineProcess, codex_executable

COMMAND_APPROVAL = "item/commandExecution/requestApproval"
FILE_APPROVAL = "item/fileChange/requestApproval"
PERMISSIONS_APPROVAL = "item/permissions/requestApproval"
APPROVAL_LABELS = {
    COMMAND_APPROVAL: "命令审批",
    FILE_APPROVAL: "文件写入审批",
    PERMISSIONS_APPROVAL: "权限审批",
}


@dataclass
class _RpcWaiter:
    event: threading.Event = field(default_factory=threading.Event)
    result: Any = None
    error: str | None = None


@dataclass
class _ActiveSession:
    session_id: str
    thread_id: str = ""
    turn_id: str = ""
    mode: str = "companion"
    spoken: bool = False
    stopping: bool = False
    active: bool = False
    items: dict[str, dict[str, Any]] = field(default_factory=dict)
    approvals: dict[Any, tuple[str, dict[str, Any]]] = field(default_factory=dict)
    streamed_commands: set[str] = field(default_factory=set)
    streamed_replies: set[str] = field(default_factory=set)
    commentary_items: set[str] = field(default_factory=set)
    reply_order: list[str] = field(default_factory=list)
    reply_texts: dict[str, str] = field(default_factory=dict)
    on_reply_delta: Callable[[str, str, bool], None] | None = None
    on_turn_done: Callable[[str, str, str, str], None] | None = None

    def combined_reply(self) -> str:
        parts = [self.reply_texts[iid] for iid in self.reply_order if self.reply_texts.get(iid)]
        return "\n".join(parts)


class CodexAdapter(AgentAdapter):
    """Hosts a single persistent `codex app-server --stdio` multiplexing concurrent threads."""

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
        self._sessions: dict[str, _ActiveSession] = {}
        self._thread_to_session: dict[str, str] = {}
        self._cached_options: dict[str, Any] = {
            "models": [],
            "efforts": [],
            "permissions": self._permission_options(),
            "defaultModel": "",
            "defaultEffort": "",
            "defaultPermission": "workspace-write",
        }
        self._last_activity = time.monotonic()
        self._closed = False
        self._watchdog = threading.Thread(target=self._idle_watchdog, daemon=True)
        self._watchdog.start()

    @property
    def capabilities(self) -> Capabilities:
        return Capabilities(
            steer=True,
            approval=True,
            workspace=True,
            mcp=bool(self.config.get("injectMcp", True) and self.mcp_script and self.mcp_script.is_file()),
            openUrlTemplate=str(self.config.get("openUrlTemplate") or "codex://threads/{externalId}"),
            listRemote=True,
        )

    def process_pid(self) -> int | None:
        with self._lock:
            if self._worker and self._worker.alive():
                return self._worker.pid
            return None

    def _build_env(self) -> dict[str, str]:
        env = os.environ.copy()
        # Strip parent Codex Desktop sandbox hints so Ellen runs a clean standalone app-server.
        if env.pop("CODEX_WINDOWS_REGISTERED_CORE", None) is not None:
            for key in (
                "CODEX_WINDOWS_SANDBOX_PACKAGE_FAMILY",
                "CODEX_APP_RUNTIME_CLI_PATH",
                "CODEX_SHELL",
            ):
                env.pop(key, None)
        if self.runtime_json is not None:
            env["ELLEN_RUNTIME_JSON"] = str(self.runtime_json)
        env["ELLEN_MCP_SOURCE"] = self.agent_id
        return env

    def _web_search_mode(self) -> str:
        return "live" if bool(self.config.get("webSearchEnabled", True)) else "disabled"

    def _build_command(self) -> list[str]:
        exe = str(codex_executable(str(self.config.get("executable") or "")))
        cmd = [exe, "app-server", "--stdio", "-c", f"web_search={json.dumps(self._web_search_mode())}"]
        if self.config.get("injectMcp", True) and self.mcp_script and self.mcp_script.is_file():
            mcp_args = ["-u", str(self.mcp_script.resolve()), "--source", self.agent_id]
            if self.runtime_json is not None:
                mcp_args.extend(["--runtime", str(self.runtime_json)])
            cmd.extend([
                "-c", f"mcp_servers.ellen_pet.command={json.dumps(sys.executable)}",
                "-c", f"mcp_servers.ellen_pet.args={json.dumps(mcp_args)}",
                "-c", "mcp_servers.ellen_pet.enabled=true",
            ])
        return cmd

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
                    "clientInfo": {"name": "ellen_agent", "version": "1.0.0"},
                    "capabilities": {"experimentalApi": True},
                },
                timeout=25.0,
            )
            worker.send({"method": "initialized", "params": {}})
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
            waiter.error = "Codex 后台服务已关闭。"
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

    def _rpc(self, method: str, params: dict[str, Any], timeout: float = 45.0) -> dict[str, Any]:
        with self._lock:
            worker = self._worker
            if worker is None or not worker.alive():
                raise RuntimeError("Codex 后台服务未运行。")
            self._seq += 1
            req_id = self._seq
            waiter = _RpcWaiter()
            self._waiters[req_id] = waiter
            self._last_activity = time.monotonic()
        try:
            worker.send({"id": req_id, "method": method, "params": params})
        except Exception as exc:
            with self._lock:
                self._waiters.pop(req_id, None)
            raise RuntimeError(f"发送 Codex 请求失败 ({method}): {exc}") from exc

        if not waiter.event.wait(timeout):
            with self._lock:
                self._waiters.pop(req_id, None)
            raise TimeoutError(f"Codex 在 {method} 时没有响应。")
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
            err = worker.error.strip() or "Codex 后台进程意外退出。"
            active_failed: list[_ActiveSession] = []
            with self._lock:
                if self._worker is worker:
                    self._worker = None
                    for waiter in list(self._waiters.values()):
                        waiter.error = err
                        waiter.event.set()
                    self._waiters.clear()
                    for sess in self._sessions.values():
                        if sess.active:
                            sess.active = False
                            sess.approvals.clear()
                            active_failed.append(sess)
            for sess in active_failed:
                self.emit_event(
                    "session.status",
                    {"sessionId": sess.session_id, "state": "failed", "text": err},
                )
                if sess.on_turn_done:
                    sess.on_turn_done(sess.session_id, "failed", sess.combined_reply(), err)

    def _session_for_message(self, params: dict[str, Any]) -> _ActiveSession | None:
        thread_id = params.get("threadId")
        if not thread_id and isinstance(params.get("turn"), dict):
            thread_id = params["turn"].get("threadId")
        if not thread_id and isinstance(params.get("thread"), dict):
            thread_id = params["thread"].get("id")
        if not thread_id:
            return None
        with self._lock:
            sid = self._thread_to_session.get(str(thread_id))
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

        # Server -> client RPC request (e.g. approvals)
        if method and "id" in msg:
            self._handle_server_request(worker, method, msg["id"], params)
            return

        if not method:
            return

        sess = self._session_for_message(params)
        if sess is None:
            return
        self._handle_notification(sess, method, params)

    def _handle_server_request(
        self, worker: LineProcess, method: str, request_id: Any, params: dict[str, Any]
    ) -> None:
        if method not in APPROVAL_LABELS:
            worker.send({
                "id": request_id,
                "error": {"code": -32601, "message": "This request is unavailable in Ellen."},
            })
            return

        sess = self._session_for_message(params)
        if sess is None:
            # No matching active session -> safely decline
            result = {"permissions": {}, "scope": "turn"} if method == PERMISSIONS_APPROVAL else {"decision": "decline"}
            worker.send({"id": request_id, "result": result})
            return

        with self._lock:
            sess.approvals[request_id] = (method, params)
            stopping = sess.stopping
        if stopping:
            self._send_approval_response(worker, sess, request_id, "cancel")
            return

        item = sess.items.get(str(params.get("itemId") or ""), {})
        details: list[str] = []
        for key, label in (
            ("command", "命令"),
            ("cwd", "工作目录"),
            ("grantRoot", "写入目录"),
            ("reason", "原因"),
            ("permissions", "权限"),
            ("networkApprovalContext", "网络访问"),
            ("kind", "执行方式"),
        ):
            value = params.get(key) or item.get(key)
            if value:
                content = value if isinstance(value, str) else json.dumps(value, ensure_ascii=False, indent=2)
                details.append(f"{label}  {content}")
        if item.get("changes"):
            details.append("文件  " + ", ".join(str(c.get("path", "")) for c in item["changes"]))

        self.emit_event(
            "approval.requested",
            {
                "sessionId": sess.session_id,
                "id": request_id,
                "title": APPROVAL_LABELS[method],
                "text": "\n".join(details),
            },
        )
        self.emit_event("session.status", {"sessionId": sess.session_id, "state": "waiting"})

    def _send_approval_response(
        self, worker: LineProcess, sess: _ActiveSession, request_id: Any, decision: str
    ) -> None:
        with self._lock:
            entry = sess.approvals.pop(request_id, None)
            remaining = len(sess.approvals)
        if entry is None:
            return
        method, params = entry
        if method == PERMISSIONS_APPROVAL:
            granted = params.get("permissions", {}) if decision == "accept" else {}
            result = {"permissions": granted, "scope": "turn"}
        else:
            result = {"decision": decision}
        worker.send({"id": request_id, "result": result})
        self.emit_event("approval.resolved", {"sessionId": sess.session_id, "id": request_id})
        if remaining == 0 and sess.active and not sess.stopping:
            self.emit_event("session.status", {"sessionId": sess.session_id, "state": "running"})

    def _handle_notification(self, sess: _ActiveSession, method: str, params: dict[str, Any]) -> None:
        sid = sess.session_id
        if method == "turn/started":
            turn = params.get("turn") or {}
            sess.turn_id = str(turn.get("id") or sess.turn_id)
            if sess.stopping:
                self.interrupt(sid)
            else:
                self.emit_event("session.status", {"sessionId": sid, "state": "running"})
        elif method == "turn/completed":
            turn = params.get("turn") or {}
            status = str(turn.get("status") or "completed")
            err_msg = str((turn.get("error") or {}).get("message") or "")
            if status == "completed":
                mapped = "completed"
            elif status in ("interrupted", "cancelled") or sess.stopping:
                mapped = "interrupted"
            else:
                mapped = "failed"
            with self._lock:
                sess.active = False
                sess.stopping = False
                sess.approvals.clear()
            final_reply = sess.combined_reply()
            if sess.on_reply_delta and final_reply:
                sess.on_reply_delta(sid, final_reply, True)
            if sess.on_turn_done:
                sess.on_turn_done(sid, mapped, final_reply, err_msg)
            self.emit_event(
                "session.status",
                {"sessionId": sid, "state": mapped, "text": err_msg},
            )
        elif method in ("item/started", "item/completed"):
            item = params.get("item") or {}
            item_id = str(item.get("id") or "")
            if item_id:
                sess.items[item_id] = item
            itype = item.get("type")
            if method == "item/started":
                if itype == "commandExecution":
                    self.emit_event("session.progress", {"sessionId": sid, "text": "执行命令  " + str(item.get("command") or "")})
                elif itype == "fileChange":
                    paths = ", ".join(str(c.get("path", "")) for c in item.get("changes", []))
                    self.emit_event("session.progress", {"sessionId": sid, "text": "修改文件  " + paths})
                elif itype == "mcpToolCall":
                    srv = item.get("server") or ""
                    tool = item.get("tool") or ""
                    self.emit_event("session.progress", {"sessionId": sid, "text": f"调用工具  {srv}.{tool}"})
                elif itype == "webSearch":
                    query = str(item.get("query") or "").strip()
                    self.emit_event("session.progress", {"sessionId": sid, "text": f"联网搜索  {query}" if query else "正在联网搜索…"})
                elif itype == "agentMessage" and item.get("phase") == "commentary" and item_id:
                    sess.commentary_items.add(item_id)
            else:  # item/completed
                if itype == "commandExecution":
                    out = item.get("aggregatedOutput")
                    if out and item_id not in sess.streamed_commands:
                        self.emit_event("session.output", {"sessionId": sid, "text": str(out)})
                    code = item.get("exitCode")
                    if code is not None:
                        self.emit_event("session.progress", {"sessionId": sid, "text": f"命令结束，退出码 {code}"})
                elif itype == "mcpToolCall":
                    if item.get("error"):
                        self.emit_event("session.progress", {"sessionId": sid, "text": f"工具失败  {item.get('tool')}: {item.get('error')}"})
                elif itype == "agentMessage":
                    reply = str(item.get("text") or "")
                    if item_id not in sess.streamed_replies and reply:
                        self.emit_event("session.output", {"sessionId": sid, "text": reply})
                    if item.get("phase") != "commentary" and reply:
                        key = item_id or f"__anon_{len(sess.reply_order)}"
                        if key not in sess.reply_texts:
                            sess.reply_order.append(key)
                        sess.reply_texts[key] = reply
        elif method == "item/commandExecution/outputDelta":
            item_id = str(params.get("itemId") or "")
            if item_id:
                sess.streamed_commands.add(item_id)
            delta = str(params.get("delta") or "")
            if delta:
                self.emit_event("session.output", {"sessionId": sid, "text": delta})
        elif method == "item/agentMessage/delta":
            item_id = str(params.get("itemId") or "")
            if item_id:
                sess.streamed_replies.add(item_id)
            delta = str(params.get("delta") or "")
            if delta:
                self.emit_event("session.output", {"sessionId": sid, "text": delta})
                if item_id not in sess.commentary_items:
                    key = item_id or "__delta"
                    if key not in sess.reply_texts:
                        sess.reply_order.append(key)
                        sess.reply_texts[key] = ""
                    sess.reply_texts[key] += delta
                    if sess.on_reply_delta:
                        sess.on_reply_delta(sid, sess.combined_reply(), False)
        elif method == "turn/plan/updated":
            for step in params.get("plan", []):
                self.emit_event(
                    "session.progress",
                    {"sessionId": sid, "text": f"{step.get('status', '')}  {step.get('step', '')}"},
                )
        elif method == "serverRequest/resolved":
            req_id = params.get("requestId")
            with self._lock:
                removed = sess.approvals.pop(req_id, None) is not None
                remaining = len(sess.approvals)
            if removed:
                self.emit_event("approval.resolved", {"sessionId": sid, "id": req_id})
                if remaining == 0 and sess.active and not sess.stopping:
                    self.emit_event("session.status", {"sessionId": sid, "state": "running"})

    @staticmethod
    def _permission_options() -> list[dict[str, str]]:
        return [
            {"value": "read-only", "label": "只读 · 询问审批 (read-only)"},
            {"value": "workspace-write", "label": "工作区可写 · 询问审批 (workspace-write)"},
            {"value": "workspace-auto", "label": "工作区可写 · 免审批 (workspace-write + never)"},
            {"value": "danger-full-access", "label": "完全访问 · 免审批（慎用）(danger-full-access)"},
        ]

    def _resolve_permissions(self, mode: str) -> tuple[str, str]:
        perm = str(self.config.get("permissionMode") or "").strip().lower()
        if perm == "read-only":
            return ("read-only", "on-request")
        if perm == "workspace-write":
            return ("workspace-write", "on-request")
        if perm == "workspace-auto":
            return ("workspace-write", "never")
        if perm == "danger-full-access":
            return ("danger-full-access", "never")
        # Default behavior when unset: workspace mode can write workspace with approval; companion is read-only
        return ("workspace-write" if mode == "workspace" else "read-only", "on-request")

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
                sess = _ActiveSession(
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
            sess.reply_order.clear()
            sess.reply_texts.clear()
            sess.items.clear()
            sess.approvals.clear()
            sess.streamed_commands.clear()
            sess.streamed_replies.clear()
            sess.commentary_items.clear()
            existing_thread = external_id or sess.thread_id

        sandbox, approval_policy = self._resolve_permissions(mode)
        options: dict[str, Any] = {
            "cwd": str(workspace),
            "approvalPolicy": approval_policy,
            "sandbox": sandbox,
            "config": {"web_search": self._web_search_mode()},
        }
        if model := str(self.config.get("model") or "").strip():
            options["model"] = model
        if instructions:
            options["developerInstructions"] = instructions

        try:
            if existing_thread:
                try:
                    res = self._rpc(
                        "thread/resume",
                        {**options, "threadId": existing_thread, "excludeTurns": True},
                        timeout=30.0,
                    )
                except RuntimeError:
                    # If the previous thread no longer exists, transparently start a fresh thread
                    res = self._rpc("thread/start", options, timeout=30.0)
            else:
                res = self._rpc("thread/start", options, timeout=30.0)

            thread_id = str((res.get("thread") or {}).get("id") or "")
            if not thread_id:
                raise RuntimeError("Codex 未返回有效的 threadId。")

            with self._lock:
                sess.thread_id = thread_id
                self._thread_to_session[thread_id] = session_id

            self.emit_event(
                "session.ready",
                {
                    "sessionId": session_id,
                    "agentId": self.agent_id,
                    "externalId": thread_id,
                    "openUrl": self.open_url(thread_id),
                    "capabilities": self.capabilities.to_dict(),
                    "pid": worker.pid,
                },
            )

            full_prompt = f"{context_prefix}\n{prompt}" if context_prefix else prompt
            turn_params: dict[str, Any] = {
                "threadId": thread_id,
                "input": [{"type": "text", "text": full_prompt, "textElements": []}],
            }
            if mode == "companion" and not self.config.get("reasoningEffort"):
                turn_params["effort"] = "low"
            elif effort := str(self.config.get("reasoningEffort") or "").strip():
                turn_params["effort"] = "none" if effort.lower() in ("off", "none") else effort

            started = self._rpc("turn/start", turn_params, timeout=45.0)
            turn_id = str((started.get("turn") or {}).get("id") or "")
            with self._lock:
                sess.turn_id = turn_id
            self.emit_event("session.status", {"sessionId": session_id, "state": "running"})
            if sess.stopping:
                self.interrupt(session_id)
        except Exception as exc:
            with self._lock:
                sess.active = False
            self.emit_event(
                "session.status",
                {"sessionId": session_id, "state": "failed", "text": str(exc)},
            )
            if sess.on_turn_done:
                sess.on_turn_done(session_id, "failed", "", str(exc))

    def steer(self, session_id: str, prompt: str, context_prefix: str = "") -> None:
        with self._lock:
            sess = self._sessions.get(session_id)
            worker = self._worker
            if not sess or not sess.active or not sess.thread_id or not sess.turn_id or sess.stopping:
                self.emit_event(
                    "session.steerRejected",
                    {"sessionId": session_id, "text": "当前回合已结束，请重新发送。", "prompt": prompt},
                )
                return
            if not worker or not worker.alive():
                self.emit_event(
                    "session.steerRejected",
                    {"sessionId": session_id, "text": "Codex 后台服务未运行。", "prompt": prompt},
                )
                return
            thread_id = sess.thread_id
            turn_id = sess.turn_id

        full_prompt = f"{context_prefix}\n{prompt}" if context_prefix else prompt
        try:
            self._rpc(
                "turn/steer",
                {
                    "threadId": thread_id,
                    "expectedTurnId": turn_id,
                    "input": [{"type": "text", "text": full_prompt, "textElements": []}],
                },
                timeout=20.0,
            )
            self.emit_event("session.steered", {"sessionId": session_id, "text": prompt})
        except Exception as exc:
            self.emit_event(
                "session.steerRejected",
                {"sessionId": session_id, "text": str(exc), "prompt": prompt},
            )

    def interrupt(self, session_id: str) -> None:
        with self._lock:
            sess = self._sessions.get(session_id)
            worker = self._worker
            if not sess:
                return
            sess.stopping = True
            pending_approvals = list(sess.approvals.keys())
            thread_id = sess.thread_id
            turn_id = sess.turn_id

        if worker and worker.alive():
            for req_id in pending_approvals:
                self._send_approval_response(worker, sess, req_id, "cancel")
            if thread_id and turn_id:
                try:
                    self._rpc("turn/interrupt", {"threadId": thread_id, "turnId": turn_id}, timeout=10.0)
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
        self._send_approval_response(worker, sess, request_id, decision)

    def list_remote(self, limit: int = 20) -> list[dict[str, Any]]:
        self._ensure_worker()
        res = self._rpc("thread/list", {"limit": max(1, min(100, int(limit)))}, timeout=15.0)
        items = []
        for thread in res.get("data", []):
            if not isinstance(thread, dict):
                continue
            tid = str(thread.get("id") or "")
            if not tid:
                continue
            items.append({
                "agentId": self.agent_id,
                "externalId": tid,
                "title": str(thread.get("name") or thread.get("preview") or tid[:12]),
                "workspace": str(thread.get("cwd") or ""),
                "openUrl": self.open_url(tid),
                "updatedAt": thread.get("updatedAt") or 0,
            })
        return items

    def probe_options(self) -> dict[str, Any]:
        with self._lock:
            if self._cached_options.get("models"):
                return dict(self._cached_options)
        self._ensure_worker()
        res = self._rpc("model/list", {}, timeout=20.0)
        models: list[dict[str, Any]] = []
        efforts_seen: dict[str, str] = {}
        default_model = ""
        default_effort = ""
        for item in res.get("data", []):
            if not isinstance(item, dict) or item.get("hidden"):
                continue
            val = str(item.get("model") or item.get("id") or "").strip()
            if not val:
                continue
            name = str(item.get("displayName") or val).strip()
            label = f"{name} ({val})" if name != val else val
            m_efforts: list[str] = []
            for eff in item.get("supportedReasoningEfforts", []):
                if isinstance(eff, dict):
                    ev = str(eff.get("reasoningEffort") or "").strip()
                    if ev:
                        m_efforts.append(ev)
                        efforts_seen.setdefault(ev, ev)
            m_default_eff = str(item.get("defaultReasoningEffort") or (m_efforts[0] if m_efforts else "low")).strip()
            models.append({"value": val, "label": label, "efforts": m_efforts, "defaultEffort": m_default_eff})
            if item.get("isDefault") and not default_model:
                default_model = val
                default_effort = m_default_eff
        if not default_model and models:
            default_model = models[0]["value"]
            default_effort = models[0].get("defaultEffort") or "low"
        efforts = [{"value": k, "label": v} for k, v in efforts_seen.items()]
        result = {
            "models": models,
            "efforts": efforts,
            "permissions": self._permission_options(),
            "defaultModel": default_model,
            "defaultEffort": default_effort or (efforts[0]["value"] if efforts else "low"),
            "defaultPermission": "workspace-write",
        }
        with self._lock:
            self._cached_options = result
        return result

    def close(self) -> None:
        self._closed = True
        with self._lock:
            self._close_worker_locked()

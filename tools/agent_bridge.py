#!/usr/bin/env python3
"""Persistent generic Agent Host and local speech worker for Ellen Desktop Pet."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from datetime import datetime
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import threading
import time
from typing import Any
import urllib.error
import urllib.request

from agent_adapters import ADAPTER_TYPES, AgentAdapter, Cancelled, LineProcess
from agent_adapters.base import DSH_LAUNCHERS, agy_command, codex_executable, dsh_acp_args, dsh_command

# --- Inline fallback tags (for non-MCP backends) and emotion tags ---
MEMORY_TAG = re.compile(r"\[\s*(?:mem|memory|记忆)\s*[:：]\s*([^\]\r\n]+)\]", re.I)
ACTION_TAG = re.compile(r"\[\s*(?:act|action|动作)\s*[:：]\s*([^\]\r\n]+)\]", re.I)

EMOTION_ALIASES = {
    "calm": "calm", "normal": "calm", "neutral": "calm", "平静": "calm", "日常": "calm",
    "lazy": "lazy", "sleepy": "lazy", "tired": "lazy", "慵懒": "lazy", "犯困": "lazy",
    "happy": "happy", "joy": "happy", "sweet": "happy", "开心": "happy", "愉快": "happy",
    "tsundere": "tsundere", "annoyed": "tsundere", "complain": "tsundere", "傲娇": "tsundere", "吐槽": "tsundere", "嫌麻烦": "tsundere",
    "serious": "serious", "work": "serious", "reliable": "serious", "认真": "serious", "严肃": "serious",
}
_EMOTION_NAMES = "|".join(re.escape(name) for name in sorted(EMOTION_ALIASES, key=len, reverse=True))
EMOTION_TAG = re.compile(rf"\[[ \t]*({_EMOTION_NAMES})[ \t]*\](?!\()", re.I)

SOURCE_MARKER = re.compile(r"\[来源\]|【来源】|(?:^|\n)来源[:：]", re.M)
CITATION_MARK = re.compile(r"\ue200[^\ue201]*\ue201")
SENTENCE_SPLIT = re.compile(r"[。！？!?；;\n]+|\.(?=\s|$)|…{2,}")
FENCED_CODE = re.compile(r"```[\s\S]*?```|```[\s\S]*$")
INLINE_CODE = re.compile(r"`([^`\n]+)`")
MD_LINK = re.compile(r"\[([^\]]+)\]\((?:https?://|file://)[^)]+\)")
UNCLOSED_MD_LINK = re.compile(r"\[[^\]]*(?:\]\([^)]*)?$")
RAW_URL = re.compile(r"(?:https?://|file://)[^\s）)\]>]+")
ABS_WIN_PATH = re.compile(r"(?i)(?:/?[A-Z]:[\\/][^\s\"'）)\]>`]+)")
LINE_ANCHOR = re.compile(r"#L\d+(?:-L?\d+)?")
MD_DECOR = re.compile(r"(?:^|\n)\s{0,3}(?:#{1,6}\s+|[-*+]\s+|\d+\.\s+|>\s*)")
MD_EMPH = re.compile(r"(\*\*|__|\*|~~)")

ACTION_OUTFIT_MAP = {
    "school": "school", "校服": "school", "制服": "school", "学生装": "school",
    "maid": "maid", "女仆": "maid", "女仆装": "maid", "家政服": "maid",
}
ACTION_MOTION_MAP = {
    "auto": "auto", "自动": "auto", "自动轮播": "auto", "轮播": "auto",
    "seated": "seated", "sit": "seated", "rest": "seated", "坐": "seated", "坐下": "seated", "坐下休息": "seated", "休息": "seated",
    "stand": "stand", "standing": "stand", "站": "stand", "站起": "stand", "站起来": "stand", "起身": "stand",
    "campus": "campus", "城市站立": "campus", "常规站立": "campus", "站立": "campus",
    "relaxed": "relaxed", "抱臂": "relaxed", "抱臂放松": "relaxed", "放松": "relaxed",
    "thinking": "thinking", "托腮": "thinking", "托腮思考": "thinking", "思考": "thinking",
    "curious": "curious", "抬手": "curious", "抬手轻动": "curious", "挥手": "curious", "好奇": "curious",
}

COMPANION_MCP_RULES = """
回复与工具使用规则：
1. 你正在桌面宠物「艾莲·乔」的陪伴模式下与用户聊天。保持艾莲简短自然的中文口语风格，回复开头带一个情绪标签：[calm]、[lazy]、[happy]、[tsundere] 或 [serious]。
2. 当本轮提供了 [相关绝区零记忆与背景设定] 时，用艾莲第一人称自然带出，不要像百科词条一样背诵。
3. 若问题涉及最新资讯、版本更新、实时信息或你不确定事实，可直接联网搜索后再用艾莲口吻简洁回答，不要直接说不知道。
4. 你已挂载 `ellen_pet` MCP 工具：
   - 当用户明确要求你坐下、站起来、切换动作或恢复自动轮播时，调用 `ellen_set_pose`。
   - 当用户明确要求换校服或女仆装时，调用 `ellen_set_outfit`。
   - 当用户让你看屏幕、看看当前画面/界面/报错，或问你“能不能看到我的屏幕”并希望你查看时，直接调用 `ellen_capture_screen` 截屏查看（若返回的不是内联图片，可用读文件工具查看返回 JSON 中的 `path` 截图文件）；不要未调用就直接说看不到屏幕。若返回权限被关闭，再温和提醒用户在「设置 → Agent」中勾选允许截屏。
   - 当用户明确表达长期偏好、称呼、习惯或要求记住某事时，调用 `ellen_memory_save`（使用简短准确的 key 和 value）。
   - 当用户要求忘掉或删除某项记忆时，调用 `ellen_memory_forget`。
   - 若用户没有要求切换动作/服装或看屏幕，不要主动调用 pose/outfit/capture_screen 工具。
   - 不要输出 `[act: ...]` 或 `[mem: ...]` 文本标签，始终使用上面的 MCP 工具。
"""

COMPANION_FALLBACK_RULES = """
回复规则：
1. 你正在桌面宠物「艾莲·乔」的陪伴模式下与用户聊天。回复开头带一个情绪标签：[calm]、[lazy]、[happy]、[tsundere] 或 [serious]。
2. 当用户明确要求换服装或切动作时，在末尾附加不可见标签：[act: outfit=school|maid] 或 [act: motion=seated|stand|campus|relaxed|thinking|curious|auto]。
3. 当用户明确表达长期偏好或约定时，在末尾附加 [mem: 键: 值]。
"""

WORKSPACE_LIGHT_RULES = """
你正在桌面宠物「艾莲·乔」的工作模式中协助用户处理代码或工程任务。
- 技术分析、代码修改、命令执行和结论必须保持完全严谨、准确、专业，不要因为人设省略技术细节。
- 对外汇报结果或简短回复时，可保持艾莲简短干练、自然口语化的轻微口吻（不要啰嗦或角色扮演跑偏），回复开头先用 1–2 句自然中文概括结论，方便桌面气泡展示与语音播报。
- 当前界面为纯文本日志与桌面气泡，请不要输出 `[文件名](file:///...)` 形式的 Markdown 文件链接；提及文件直接写简洁相对路径（如 `src/desktop/profile.h`）即可。
- 如果用户要求在完成任务后控制桌宠（如坐下休息、换装、语音提醒）或记住/忘掉长期偏好，直接调用已挂载的 `ellen_pet` MCP 工具（`ellen_set_pose`、`ellen_set_outfit`、`ellen_speak`、`ellen_memory_save`、`ellen_memory_forget`、`ellen_capture_screen`）。
- 如果用户让你看屏幕、排查界面问题或询问屏幕上显示的内容，直接调用 `ellen_capture_screen` 截屏查看（若客户端未直接渲染内联图片，可读取返回的 `path` PNG 文件），不要直接拒绝说看不到屏幕。
"""

WORKSPACE_OFF_MCP_RULES = """
你正在协助用户处理工程任务。当前界面为纯文本日志与桌面气泡，请不要输出 `[文件名](file:///...)` 形式的 Markdown 文件链接，提及文件时直接写简洁相对路径即可。如果用户明确要求控制 Ellen 桌宠动作/服装/语音、查看当前桌面屏幕画面或读写长期记忆，可调用已挂载的 `ellen_pet` MCP 工具（包含 `ellen_capture_screen`）。
"""


def _compile_tag_strippers(pattern: re.Pattern[str]) -> tuple[re.Pattern[str], re.Pattern[str]]:
    expr = pattern.pattern
    standalone = re.compile(rf"(?m)^[ \t]*(?:{expr})(?:[ \t]*(?:{expr}))*[ \t]*(?:\r?\n|$)", pattern.flags)
    inline = re.compile(rf"[ \t]*(?:{expr})(?:[ \t]*(?:{expr}))*[ \t]*", pattern.flags)
    return standalone, inline


_MEMORY_STRIPPERS = _compile_tag_strippers(MEMORY_TAG)
_ACTION_STRIPPERS = _compile_tag_strippers(ACTION_TAG)
_EMOTION_STRIPPERS = _compile_tag_strippers(EMOTION_TAG)


def _strip_tags(text: str, strippers: tuple[re.Pattern[str], re.Pattern[str]]) -> str:
    standalone, inline = strippers
    text = standalone.sub("", text)
    return inline.sub("", text)


def parse_inline_actions(raw: str) -> list[dict[str, str]]:
    found: list[dict[str, str]] = []
    seen: set[tuple[str, str]] = set()
    for body in ACTION_TAG.findall(raw or ""):
        for part in re.split(r"[,，;；]+", body):
            token = part.strip()
            if not token:
                continue
            item = None
            if any(sep in token for sep in ("=", ":", "：")):
                k, v = re.split(r"[=:：]", token, maxsplit=1)
                k, v = k.strip().lower(), v.strip().lower()
                if k in ("outfit", "服装", "换装", "衣服") and v in ACTION_OUTFIT_MAP:
                    item = ("outfit", ACTION_OUTFIT_MAP[v])
                elif k in ("motion", "pose", "动作", "姿势") and v in ACTION_MOTION_MAP:
                    item = ("motion", ACTION_MOTION_MAP[v])
            else:
                v = token.lower()
                if v in ACTION_OUTFIT_MAP:
                    item = ("outfit", ACTION_OUTFIT_MAP[v])
                elif v in ACTION_MOTION_MAP:
                    item = ("motion", ACTION_MOTION_MAP[v])
            if item and item not in seen:
                seen.add(item)
                found.append({"type": item[0], "value": item[1]})
    return found


def strip_reply_tags(raw: str, finished: bool = False) -> tuple[str, str]:
    visible = CITATION_MARK.sub("", raw or "").split("\ue200", 1)[0]
    visible = _strip_tags(visible, _MEMORY_STRIPPERS)
    visible = _strip_tags(visible, _ACTION_STRIPPERS)
    if not finished:
        last_open = visible.rfind("[")
        if last_open > visible.rfind("]") and "\n" not in visible[last_open:] and "\r" not in visible[last_open:]:
            visible = visible[:last_open]
    match = EMOTION_TAG.search(visible)
    emotion = EMOTION_ALIASES.get(match.group(1).lower(), "calm") if match else "calm"
    visible = _strip_tags(visible, _EMOTION_STRIPPERS)
    return emotion, visible.strip()


def _shorten_abs_path(match: re.Match[str]) -> str:
    raw = LINE_ANCHOR.sub("", match.group(0)).rstrip(".,;:!?")
    parts = [p for p in re.split(r"[\\/]+", raw) if p]
    return parts[-1] if parts else ""


def clean_for_speech(text: str) -> str:
    body = SOURCE_MARKER.split(text, maxsplit=1)[0].rstrip()
    has_code_block = "```" in body
    body = FENCED_CODE.sub(" ", body)
    body = MD_LINK.sub(r"\1", body)
    body = RAW_URL.sub("", body)
    body = ABS_WIN_PATH.sub(_shorten_abs_path, body)
    body = LINE_ANCHOR.sub("", body)
    body = INLINE_CODE.sub(r"\1", body)
    body = MD_DECOR.sub("\n", body)
    body = MD_EMPH.sub("", body)
    body = re.sub(r"[ \t]+", " ", body)
    body = re.sub(r"\n{2,}", "\n", body).strip()
    if has_code_block and not body:
        return "代码部分已经整理好了，可以直接在活动面板查看。"
    return body


def clean_for_bubble(text: str) -> str:
    body = SOURCE_MARKER.split(text, maxsplit=1)[0].rstrip()
    body = FENCED_CODE.sub(" ", body)
    body = MD_LINK.sub(r"\1", body)
    body = RAW_URL.sub("", body)
    body = ABS_WIN_PATH.sub(_shorten_abs_path, body)
    body = LINE_ANCHOR.sub("", body)
    body = INLINE_CODE.sub(r"\1", body)
    body = MD_EMPH.sub("", body)

    # Prefer the concise opening natural-language paragraph before technical bullet lists
    paragraphs = [p.strip() for p in re.split(r"\n\s*\n", body) if p.strip()]
    if paragraphs:
        first = MD_DECOR.sub(" ", paragraphs[0]).strip()
        first = re.sub(r"\s+", " ", first).strip()
        if len(first) >= 12 and len(paragraphs) > 1:
            return first.rstrip("：:")
    cleaned = MD_DECOR.sub(" ", body)
    cleaned = re.sub(r"\s+", " ", cleaned).strip()
    return cleaned or "处理完成了，可以在活动面板查看详情。"


class SpeechFormatter:
    """Streams cleaned, sentence-split spoken chunks from raw model output."""

    def __init__(self, max_spoken_chars: int = 260):
        self.spoken_offset = 0
        self.emitted_chars = 0
        self.max_spoken_chars = max_spoken_chars
        self.emotion = "calm"
        self.code_notice_sent = False

    def feed(self, raw: str, finished: bool = False) -> tuple[str, str, list[tuple[str, str]]]:
        emotion, visible = strip_reply_tags(raw, finished)
        self.emotion = emotion
        # Pause streaming inside unclosed fenced code blocks
        if not finished and raw.count("```") % 2 == 1:
            return emotion, visible, []

        stream_source = visible
        if not finished:
            # Hold back any incomplete trailing Markdown link "[label](file:///..." until ')' arrives
            stream_source = UNCLOSED_MD_LINK.sub("", stream_source)

        spoken_body = clean_for_speech(stream_source)
        chunks: list[tuple[str, str]] = []
        if self.emitted_chars >= self.max_spoken_chars:
            return emotion, visible, chunks

        for match in SENTENCE_SPLIT.finditer(spoken_body, self.spoken_offset):
            piece = spoken_body[self.spoken_offset:match.end()].strip()
            self.spoken_offset = match.end()
            if not piece.strip("。！？!?；;.… \t\n,，"):
                continue
            if self.emitted_chars + len(piece) > self.max_spoken_chars and self.emitted_chars > 0:
                self.emitted_chars = self.max_spoken_chars
                break
            chunks.append((piece, emotion))
            self.emitted_chars += len(piece)
            if self.emitted_chars >= self.max_spoken_chars:
                break

        if finished and self.emitted_chars < self.max_spoken_chars:
            tail = spoken_body[self.spoken_offset:].strip()
            if tail and tail.strip("。！？!?；;.… \t\n,，"):
                remaining = self.max_spoken_chars - self.emitted_chars
                if len(tail) > remaining and remaining > 20:
                    tail = tail[:remaining].rstrip("，,、 ") + "。"
                chunks.append((tail, emotion))
                self.emitted_chars += len(tail)
                self.spoken_offset = len(spoken_body)

        return emotion, visible, chunks


@dataclass(frozen=True)
class KnowledgeCard:
    title: str
    keywords: tuple[str, ...]
    body: str


class KnowledgeBase:
    """Hot-reloading markdown lorebook for Ellen's ZZZ worldview and relationships."""

    HEADING = re.compile(r"^##\s+(.+?)\s*$")
    KW_LINE = re.compile(r"^(?:关键词|关键字|keywords?)\s*[:：]\s*(.+)$", re.I)
    KW_SPLIT = re.compile(r"[,，、;/|]+")
    TITLE_SPLIT = re.compile(r"[、，,/（）()—\-\s与和及《》「」]+")

    def __init__(self, roots: list[Path]):
        self.roots = [Path(r) for r in roots if r]
        self._signature = None
        self._cards: list[KnowledgeCard] = []

    def _discover_files(self) -> list[Path]:
        files: list[Path] = []
        for root in self.roots:
            if not root.is_dir():
                continue
            for path in sorted(root.glob("*.md")):
                if path.name.lower() == "readme.md":
                    continue
                files.append(path)
        return files

    @classmethod
    def _parse_markdown(cls, text: str) -> list[KnowledgeCard]:
        cards: list[KnowledgeCard] = []
        current_title = ""
        current_lines: list[str] = []

        def flush() -> None:
            if not current_title or not current_lines:
                return
            keywords: list[str] = []
            body_lines: list[str] = []
            for idx, raw in enumerate(current_lines):
                stripped = raw.strip()
                if not stripped or stripped.startswith(">"):
                    continue
                if idx == 0 or not body_lines:
                    m = cls.KW_LINE.match(stripped)
                    if m:
                        for token in cls.KW_SPLIT.split(m.group(1)):
                            t = token.strip().lower()
                            if t and t not in keywords:
                                keywords.append(t)
                        continue
                body_lines.append(stripped)
            for token in cls.TITLE_SPLIT.split(current_title):
                t = token.strip().lower()
                if len(t) >= 2 and t not in keywords:
                    keywords.append(t)
            if body_lines:
                cards.append(KnowledgeCard(current_title, tuple(keywords), "\n".join(body_lines)))

        for line in text.splitlines():
            m = cls.HEADING.match(line)
            if m:
                flush()
                current_title = m.group(1).strip()
                current_lines = []
            elif current_title:
                current_lines.append(line)
        flush()
        return cards

    def _reload_if_needed(self) -> None:
        files = self._discover_files()
        sig = []
        for path in files:
            try:
                st = path.stat()
                sig.append((str(path), st.st_mtime_ns, st.st_size))
            except OSError:
                continue
        sig_tuple = tuple(sig)
        if sig_tuple == self._signature:
            return
        by_title: dict[str, KnowledgeCard] = {}
        for path in files:
            try:
                text = path.read_text(encoding="utf-8-sig")
            except OSError:
                continue
            for card in self._parse_markdown(text):
                by_title[card.title] = card
        self._cards = list(by_title.values())
        self._signature = sig_tuple

    def retrieve(self, query: str, max_cards: int = 4, max_chars: int = 1100) -> str:
        self._reload_if_needed()
        if not self._cards:
            return ""
        q_low = (query or "").lower()
        scored = []
        for idx, card in enumerate(self._cards):
            score = 0
            for kw in card.keywords:
                weight = max(1, min(len(kw), 5))
                if kw in q_low:
                    score += 3 * weight
            if score > 0:
                scored.append((score, -idx, card))
        if not scored:
            return ""
        scored.sort(reverse=True)
        chosen: list[str] = []
        total_chars = 0
        for _, _, card in scored[:max_cards]:
            block = f"【{card.title}】\n{card.body}"
            if chosen and total_chars + len(block) > max_chars:
                continue
            chosen.append(block)
            total_chars += len(block)
        return "\n".join(chosen)


def read_json(path: Path, default: Any) -> Any:
    if path.is_file():
        try:
            return json.loads(path.read_text(encoding="utf-8-sig"))
        except Exception:
            return default
    return default


def save_json_atomic(path: Path, data: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(f".{os.getpid()}.{threading.get_ident()}.tmp")
    try:
        tmp.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        tmp.replace(path)
    finally:
        tmp.unlink(missing_ok=True)


def load_l1_memory(native: Path) -> list[dict[str, Any]]:
    """Read chat/memory.json in v2 format, auto-migrating v1 string[] entries."""
    mem_path = native / "chat" / "memory.json"
    raw = read_json(mem_path, {})
    if not isinstance(raw, dict):
        return []
    raw_items = raw.get("items")
    if not isinstance(raw_items, list):
        return []

    items: list[dict[str, Any]] = []
    migrated = False
    now_iso = datetime.now().astimezone().isoformat(timespec="seconds")
    for idx, entry in enumerate(raw_items):
        if isinstance(entry, dict) and entry.get("key") and entry.get("value"):
            items.append({
                "id": str(entry.get("id") or f"m_{idx+1}"),
                "category": str(entry.get("category") or "preference"),
                "key": str(entry["key"]).strip(),
                "value": str(entry["value"]).strip(),
                "source": str(entry.get("source") or "legacy"),
                "updatedAt": str(entry.get("updatedAt") or now_iso),
            })
        elif isinstance(entry, str) and entry.strip():
            migrated = True
            text = entry.strip()
            m = re.match(r"^([^:：]{1,16})[:：]\s*(.+)$", text)
            key = m.group(1).strip() if m else f"记忆{idx + 1}"
            val = m.group(2).strip() if m else text
            items.append({
                "id": f"m_migrated_{idx + 1}",
                "category": "preference",
                "key": key,
                "value": val,
                "source": "migrated",
                "updatedAt": now_iso,
            })
    if migrated and raw.get("version") != 2:
        try:
            save_json_atomic(mem_path, {"version": 2, "items": items})
        except OSError:
            pass
    return items


def upsert_l1_memory(
    native: Path,
    key: str,
    value: str,
    category: str = "preference",
    source: str = "fallback",
    runtime_json: Path | None = None,
) -> None:
    key = " ".join(key.split())[:64]
    value = " ".join(value.split())[:240]
    if not key or not value:
        return
    # Prefer LocalServer POST /v1/memory so C++ LocalServer stays the single writer
    rt_path = runtime_json or (native / "runtime.json")
    if rt_path.is_file():
        try:
            rt = json.loads(rt_path.read_text(encoding="utf-8-sig"))
            port = int(rt.get("port") or 0)
            token = str(rt.get("token") or "")
            if port and token:
                body = json.dumps(
                    {"key": key, "value": value, "category": category or "preference", "source": source},
                    ensure_ascii=False,
                ).encode("utf-8")
                req = urllib.request.Request(
                    f"http://127.0.0.1:{port}/v1/memory",
                    data=body,
                    headers={
                        "Authorization": f"Bearer {token}",
                        "Content-Type": "application/json; charset=utf-8",
                    },
                    method="POST",
                )
                with urllib.request.urlopen(req, timeout=3.0) as resp:
                    if 200 <= resp.status < 300:
                        return
        except Exception:
            pass

    items = load_l1_memory(native)
    now_iso = datetime.now().astimezone().isoformat(timespec="seconds")
    for item in items:
        if item["key"].lower() == key.lower():
            item["key"] = key
            item["value"] = value
            item["category"] = category or item.get("category") or "preference"
            item["source"] = source
            item["updatedAt"] = now_iso
            save_json_atomic(native / "chat" / "memory.json", {"version": 2, "items": items[-64:]})
            return
    items.append({
        "id": f"m_{int(time.time() * 1000)}",
        "category": category or "preference",
        "key": key,
        "value": value,
        "source": source,
        "updatedAt": now_iso,
    })
    save_json_atomic(native / "chat" / "memory.json", {"version": 2, "items": items[-64:]})


def load_l2_summaries(native: Path, limit: int = 3) -> list[str]:
    sessions_path = native / "work" / "sessions.json"
    raw = read_json(sessions_path, {})
    entries = raw.get("sessions", []) if isinstance(raw, dict) else (raw if isinstance(raw, list) else [])
    summaries: list[str] = []
    for s in sorted(entries, key=lambda x: int(x.get("updatedAt", 0)) if isinstance(x, dict) else 0, reverse=True):
        if not isinstance(s, dict):
            continue
        title = str(s.get("title") or "").strip()
        preview = str(s.get("lastReplyPreview") or "").strip()
        state = str(s.get("state") or "")
        if not title:
            continue
        snippet = f"{title}（{state}）"
        if preview:
            snippet += f"：{preview[:45]}"
        summaries.append(snippet[:64])
        if len(summaries) >= limit:
            break
    return summaries


# --- Local STT / TTS wrappers ---
class TtsWorker:
    def __init__(self, assets: Path, config: dict[str, Any], python_executable: str = ""):
        self.assets = assets
        self.config = config
        self.python_executable = python_executable
        self.worker: LineProcess | None = None

    def close(self) -> None:
        if self.worker:
            self.worker.close()
        self.worker = None

    def prepare(self) -> None:
        if self.worker and self.worker.alive():
            return
        self.close()
        bundled = Path(__file__).resolve().with_name("tts_server.py")
        script = self.config.get("scriptPath") or bundled
        python = self.config.get("pythonExecutable") or self.python_executable or sys.executable
        self.worker = LineProcess([python, script, "--stdio"], self.assets)
        if not self.worker.read(time.monotonic() + 30.0).startswith("READY:"):
            self.close()
            raise RuntimeError("无法初始化朗读服务。")

    def request(self, **fields: Any) -> dict[str, Any]:
        try:
            self.prepare()
            assert self.worker is not None
            payload = {
                key: self.config[key]
                for key in (
                    "backend", "voice", "rate", "timeoutSeconds", "gptSovitsUrl",
                    "gptSovitsRoot", "gptSovitsConfig", "emotionRefsPath",
                    "refAudioPath", "promptText", "promptLang",
                )
                if key in self.config
            }
            self.worker.send({**payload, **fields})
            result = json.loads(self.worker.read(time.monotonic() + int(self.config.get("timeoutSeconds", 45))))
            if not result.get("ok"):
                raise RuntimeError(result.get("error", "朗读合成失败。"))
            return result
        except (TimeoutError, OSError):
            self.close()
            raise


class SttWorker:
    def __init__(self, assets: Path, config: dict[str, Any], python_executable: str = ""):
        self.assets = assets
        self.config = config
        self.python_executable = python_executable
        self.worker: LineProcess | None = None

    def close(self) -> None:
        if self.worker:
            self.worker.close()
        self.worker = None

    def ensure_ready(self, on_status: Any = None, on_ready: Any = None) -> dict[str, Any]:
        if self.worker and self.worker.alive():
            meta = getattr(self, "_ready_meta", {})
            if callable(on_ready) and isinstance(meta, dict) and meta:
                on_ready(meta)
            return meta if isinstance(meta, dict) else {}
        self.close()
        if callable(on_status):
            on_status("正在加载/下载语音模型…")
        python = self.config.get("pythonExecutable") or self.python_executable or sys.executable
        bundled = Path(__file__).resolve().with_name("stt_server.py")
        script = self.config.get("scriptPath") or bundled
        command = [
            python, script,
            "--model", str(self.config.get("model") or "small"),
            "--device", str(self.config.get("device") or "auto"),
            "--compute-type", str(self.config.get("computeType") or "auto"),
            "--beam-size", str(int(self.config.get("beamSize") or 5)),
            "--language", str(self.config.get("language") or "zh"),
        ]
        if "initialPrompt" in self.config and self.config.get("initialPrompt") is not None:
            command.extend(["--initial-prompt", str(self.config.get("initialPrompt"))])
        if cache := self.config.get("downloadRoot"):
            command.extend(["--download-root", cache])
        self.worker = LineProcess(command, self.assets)
        ready_line = self.worker.read(time.monotonic() + 300.0)
        if not ready_line.startswith("READY"):
            raise RuntimeError("语音识别服务启动失败。")
        meta: dict[str, Any] = {}
        payload = ready_line[5:].strip()
        if payload:
            try:
                parsed = json.loads(payload)
                if isinstance(parsed, dict):
                    meta = parsed
            except Exception:
                meta = {}
        self._ready_meta = meta
        if callable(on_ready):
            on_ready(meta)
        return meta

    def transcribe(self, wav_path: str, on_status: Any = None, on_ready: Any = None) -> tuple[str, dict[str, Any]]:
        try:
            was_cold = not (self.worker and self.worker.alive())
            self.ensure_ready(on_status=on_status, on_ready=(on_ready if was_cold else None))
            if was_cold and callable(on_status):
                on_status("正在转写")
            self.worker.send({"wavPath": wav_path})
            result = json.loads(self.worker.read(time.monotonic() + 60.0))
            if not result.get("ok"):
                raise RuntimeError(result.get("error", "语音识别失败。"))
            return str(result.get("text") or "").strip(), result
        except Exception:
            self.close()
            raise


def run_recognize_worker(native: Path, initial_cmd: dict[str, Any]) -> None:
    def emit_line(kind: str, **fields: Any) -> None:
        print(json.dumps({"kind": kind, **fields}, ensure_ascii=False, separators=(",", ":")), flush=True)

    stt_cfg = read_json(native / "chat" / "stt.json", {})
    cfg = read_json(native / "chat" / "config.json", {})
    assets = Path(initial_cmd.get("assets") or ".")
    recognizer = SttWorker(assets, stt_cfg, str(cfg.get("pythonExecutable") or ""))

    def emit_status(text: str) -> None:
        emit_line("sttStatus", text=text)

    def emit_ready(meta: dict[str, Any]) -> None:
        emit_line("sttReady", **meta)

    try:
        if initial_cmd.get("op") == "warmup":
            try:
                recognizer.ensure_ready(on_status=emit_status, on_ready=emit_ready)
            except Exception as exc:
                emit_line("transcriptError", id=initial_cmd.get("id", 0), text=str(exc))
            if not initial_cmd.get("persistent", False):
                return
        elif wav := initial_cmd.get("wav"):
            req_id = initial_cmd.get("id", 0)
            try:
                text, result = recognizer.transcribe(wav, on_status=emit_status, on_ready=emit_ready)
                emit_line(
                    "transcript",
                    id=req_id,
                    text=text,
                    seconds=result.get("seconds", 0.0),
                    ramMb=result.get("ramMb", 0.0),
                )
            except Exception as exc:
                emit_line("transcriptError", id=req_id, text=str(exc))
            if not initial_cmd.get("persistent", False):
                return
        else:
            emit_line("ready")
        for line in sys.stdin:
            line = line.strip()
            if not line:
                continue
            req = json.loads(line)
            if req.get("op") == "close":
                break
            req_id = req.get("id", 0)
            if req.get("op") == "warmup":
                try:
                    recognizer.ensure_ready(on_status=emit_status, on_ready=emit_ready)
                except Exception as exc:
                    emit_line("transcriptError", id=req_id, text=str(exc))
                continue
            try:
                text, result = recognizer.transcribe(req["wav"], on_status=emit_status, on_ready=emit_ready)
                emit_line(
                    "transcript",
                    id=req_id,
                    text=text,
                    seconds=result.get("seconds", 0.0),
                    ramMb=result.get("ramMb", 0.0),
                )
            except Exception as exc:
                emit_line("transcriptError", id=req_id, text=str(exc))
    finally:
        recognizer.close()


def run_speak_worker(native: Path, initial_cmd: dict[str, Any]) -> None:
    def emit_line(kind: str, **fields: Any) -> None:
        print(json.dumps({"kind": kind, **fields}, ensure_ascii=False, separators=(",", ":")), flush=True)

    tts_cfg = {**read_json(native / "chat" / "tts.json", {}), "backend": "gpt_sovits"}
    cfg = read_json(native / "chat" / "config.json", {})
    assets = Path(initial_cmd.get("assets") or ".")
    synthesizer = TtsWorker(assets, tts_cfg, str(cfg.get("pythonExecutable") or ""))
    try:
        if text := initial_cmd.get("text"):
            reply = synthesizer.request(text=text[:1500], emotion=str(initial_cmd.get("emotion") or "calm"))
            emit_line(
                "audio",
                id=initial_cmd.get("id", 0),
                wav=reply["wavBase64"],
                voice=reply.get("voice", ""),
                seconds=round(float(reply.get("ms") or 0) / 1000.0, 3),
                vramMb=reply.get("vramMb", 0.0),
                ramMb=reply.get("ramMb", 0.0),
            )
            return
        emit_line("ttsStatus", text="正在加载 GPT-SoVITS 模型…")
        try:
            warm = synthesizer.request(op="prewarm")
            emit_line(
                "ttsReady",
                backend=warm.get("backend", "gpt_sovits"),
                device=warm.get("device", "cuda"),
                vramMb=warm.get("vramMb", 0.0),
                ramMb=warm.get("ramMb", 0.0),
                loadSeconds=round(float(warm.get("ms") or 0) / 1000.0, 2),
            )
        except Exception as exc:
            emit_line("ttsError", text=str(exc))
        emit_line("ready")
        for line in sys.stdin:
            line = line.strip()
            if not line:
                continue
            req = json.loads(line)
            if req.get("op") == "close":
                break
            if req.get("op") == "prewarm":
                emit_line("ttsStatus", text="正在加载 GPT-SoVITS 模型…")
                try:
                    warm = synthesizer.request(op="prewarm")
                    emit_line(
                        "ttsReady",
                        backend=warm.get("backend", "gpt_sovits"),
                        device=warm.get("device", "cuda"),
                        vramMb=warm.get("vramMb", 0.0),
                        ramMb=warm.get("ramMb", 0.0),
                        loadSeconds=round(float(warm.get("ms") or 0) / 1000.0, 2),
                    )
                except Exception as exc:
                    emit_line("ttsError", text=str(exc))
                continue
            req_id = req.get("id", 0)
            try:
                reply = synthesizer.request(
                    text=str(req.get("text") or "")[:1500],
                    emotion=str(req.get("emotion") or "calm"),
                )
                emit_line(
                    "audio",
                    id=req_id,
                    seq=req.get("seq", 0),
                    wav=reply["wavBase64"],
                    voice=reply.get("voice", ""),
                    seconds=round(float(reply.get("ms") or 0) / 1000.0, 3),
                    vramMb=reply.get("vramMb", 0.0),
                    ramMb=reply.get("ramMb", 0.0),
                )
            except Exception as exc:
                emit_line("speechError", id=req_id, seq=req.get("seq", 0), text=str(exc))
    finally:
        synthesizer.close()


# --- Persistent Agent Host ---
class AgentHost:
    def __init__(self, native: Path, assets: Path, runtime_json: Path | None = None):
        self.native = native
        self.assets = assets
        self.runtime_json = runtime_json or (native / "runtime.json")
        self._output_lock = threading.Lock()
        self._state_lock = threading.RLock()
        self._executor = ThreadPoolExecutor(max_workers=6)

        here = Path(__file__).resolve().parent
        self.mcp_script = here / "ellen_mcp.py"
        kb_roots = [here / "knowledge", here.parent / "knowledge", assets / "knowledge", native / "chat" / "knowledge"]
        self.knowledge = KnowledgeBase(kb_roots)

        self.workspace_persona_mode = "light"  # "off" | "light" | "full"
        self.desktop_outfit = ""
        self.desktop_pose = ""
        self.agents_config = self._load_or_init_agents_config()
        self.adapters: dict[str, AgentAdapter] = {}
        self._session_agent: dict[str, str] = {}
        self._session_formatters: dict[str, SpeechFormatter] = {}
        self._session_spoken: dict[str, bool] = {}
        self._session_emitted_actions: dict[str, set[tuple[str, str]]] = {}

        self._init_adapters()

    def emit(self, kind: str, payload: dict[str, Any] | None = None, **extra: Any) -> None:
        data = {"kind": kind}
        if payload:
            data.update(payload)
        data.update(extra)
        with self._output_lock:
            print(json.dumps(data, ensure_ascii=False, separators=(",", ":")), flush=True)

    def _load_or_init_agents_config(self) -> dict[str, Any]:
        agents_path = self.native / "chat" / "agents.json"
        if agents_path.is_file():
            loaded = read_json(agents_path, {})
            if isinstance(loaded, dict) and isinstance(loaded.get("agents"), dict) and loaded["agents"]:
                # Normalize legacy verbose preset labels cleanly
                cleaned = False
                for cfg in loaded["agents"].values():
                    if not isinstance(cfg, dict):
                        continue
                    if cfg.get("label") == "DSH (DeepSeek)":
                        cfg["label"] = "DSH"
                        cleaned = True
                    elif cfg.get("label") == "Antigravity (agy)":
                        cfg["label"] = "Antigravity"
                        cleaned = True
                if cleaned:
                    try:
                        save_json_atomic(agents_path, loaded)
                    except OSError:
                        pass
                return loaded

        # Auto-generate default agents.json inheriting any executable/model from legacy provider.json
        legacy = read_json(self.native / "chat" / "provider.json", {})
        codex_legacy = (legacy.get("providers") or {}).get("codex") or {} if isinstance(legacy, dict) else {}
        codex_entry: dict[str, Any] = {
            "type": "codex",
            "label": "Codex",
            "openUrlTemplate": "codex://threads/{externalId}",
            "injectMcp": True,
        }
        if exe := str(codex_legacy.get("executable") or "").strip():
            codex_entry["executable"] = exe
        if model := str(codex_legacy.get("model") or "").strip():
            codex_entry["model"] = model

        default_cfg = {
            "defaultWorkAgent": "codex",
            "defaultVoiceAgent": "codex",
            "agents": {"codex": codex_entry},
        }
        try:
            save_json_atomic(agents_path, default_cfg)
        except OSError:
            pass
        return default_cfg

    def _build_adapter(self, agent_id: str, cfg: dict[str, Any]) -> AgentAdapter | None:
        atype = str(cfg.get("type") or "").strip().lower()
        cls = ADAPTER_TYPES.get(atype)
        if cls is None:
            return None
        return cls(
            agent_id=agent_id,
            config=cfg,
            native_dir=self.native,
            emit_event=self.emit,
            mcp_script=self.mcp_script,
            runtime_json=self.runtime_json,
            on_reply_delta=self._on_reply_delta,
            on_turn_done=self._on_turn_done,
        )

    def _init_adapters(self) -> None:
        agents = self.agents_config.get("agents") or {}
        for agent_id, cfg in agents.items():
            if not isinstance(cfg, dict):
                continue
            adapter = self._build_adapter(agent_id, cfg)
            if adapter is not None:
                self.adapters[agent_id] = adapter

    def _save_agents_config(self) -> None:
        save_json_atomic(self.native / "chat" / "agents.json", self.agents_config)

    @staticmethod
    def _detect_installed_agents() -> dict[str, bool]:
        has_codex = False
        try:
            exe = codex_executable("")
            has_codex = exe.is_file() or bool(shutil.which(str(exe)))
        except Exception:
            has_codex = False
        has_dsh = False
        try:
            dsh_command("")
            has_dsh = True
        except Exception:
            has_dsh = False
        has_agy = False
        try:
            agy_command("")
            has_agy = True
        except Exception:
            has_agy = False
        return {"codex": has_codex, "dsh": has_dsh, "agy": has_agy}

    @staticmethod
    def _parse_command_line(raw: Any) -> list[str]:
        if isinstance(raw, list):
            return [str(x).strip() for x in raw if str(x).strip()]
        text = str(raw or "").strip()
        if not text:
            return []
        try:
            parts = shlex.split(text, posix=(sys.platform != "win32"))
        except ValueError:
            parts = text.split()
        cleaned: list[str] = []
        for part in parts:
            if len(part) >= 2 and part[0] == part[-1] and part[0] in ('"', "'"):
                part = part[1:-1]
            if part:
                cleaned.append(part)
        return cleaned

    def _ensure_valid_defaults(self) -> None:
        ids = list(self.adapters.keys())
        if not ids:
            return
        if self.agents_config.get("defaultWorkAgent") not in self.adapters:
            self.agents_config["defaultWorkAgent"] = ids[0]
        if self.agents_config.get("defaultVoiceAgent") not in self.adapters:
            self.agents_config["defaultVoiceAgent"] = self.agents_config["defaultWorkAgent"]

    def upsert_agent(self, cmd: dict[str, Any]) -> None:
        raw_id = str(cmd.get("id") or "").strip()
        atype = str(cmd.get("type") or "").strip().lower()
        preset = str(cmd.get("preset") or "").strip().lower()
        if atype not in ADAPTER_TYPES:
            raise RuntimeError(f"不支持的 Agent 类型：{atype or '(空)'}")

        if not raw_id:
            if atype == "acp" and preset in ("dsh", "agy"):
                base = preset
            else:
                base = atype
            candidate = base
            idx = 2
            while candidate in (self.agents_config.get("agents") or {}):
                candidate = f"{base}-{idx}"
                idx += 1
            raw_id = candidate
        agent_id = re.sub(r"[^a-zA-Z0-9_-]", "-", raw_id).strip("-")
        if not agent_id:
            raise RuntimeError("Agent ID 不能为空，请使用字母、数字、- 或 _。")

        label = str(cmd.get("label") or "").strip() or (
            "DSH" if preset == "dsh" else (
                "Antigravity" if preset == "agy" else ("Codex" if atype == "codex" else agent_id)
            )
        )
        cfg: dict[str, Any] = {
            "type": atype,
            "label": label,
            "injectMcp": bool(cmd.get("injectMcp", True)),
        }
        if model := str(cmd.get("model") or "").strip():
            cfg["model"] = model
        if effort := str(cmd.get("reasoningEffort") or "").strip():
            cfg["reasoningEffort"] = effort
        if perm := str(cmd.get("permissionMode") or "").strip():
            cfg["permissionMode"] = perm
        if atype == "codex":
            open_url = str(cmd.get("openUrlTemplate") or "codex://threads/{externalId}").strip()
            if open_url:
                cfg["openUrlTemplate"] = open_url
            if exe := str(cmd.get("executable") or "").strip():
                cfg["executable"] = exe
        else:
            if preset in ("dsh", "agy"):
                cfg["preset"] = preset
                if exe := str(cmd.get("executable") or "").strip():
                    cfg["executable"] = exe
            else:
                parsed_cmd = self._parse_command_line(cmd.get("command"))
                if not parsed_cmd:
                    raise RuntimeError("自定义 ACP Agent 必须填写启动命令（例如 claude-agent-acp）。")
                if Path(parsed_cmd[0]).name.lower() in DSH_LAUNCHERS:
                    dsh_acp_args(parsed_cmd[1:])
                cfg["command"] = parsed_cmd
            if open_url := str(cmd.get("openUrlTemplate") or "").strip():
                cfg["openUrlTemplate"] = open_url

        old = self.adapters.get(agent_id)
        transport_keys = ("type", "preset", "executable", "command", "injectMcp")
        # DSH permissionMode is passed via DSH_PERMISSION_MODE env at worker spawn;
        # Antigravity 'bypass' uses --dangerously-skip-permissions CLI flag at spawn.
        perm_needs_restart = False
        if old is not None and old.config.get("permissionMode") != cfg.get("permissionMode"):
            if cfg.get("preset") == "dsh":
                perm_needs_restart = True
            elif cfg.get("preset") == "agy" and (
                str(old.config.get("permissionMode") or "").lower() == "bypass"
                or str(cfg.get("permissionMode") or "").lower() == "bypass"
            ):
                perm_needs_restart = True
        can_update_in_place = (
            old is not None
            and not perm_needs_restart
            and all(old.config.get(k) == cfg.get(k) for k in transport_keys)
        )
        if can_update_in_place and old is not None:
            old.config = cfg
        else:
            new_adapter = self._build_adapter(agent_id, cfg)
            if new_adapter is None:
                raise RuntimeError(f"无法初始化 Agent 适配器：{agent_id}")
            if old is not None:
                try:
                    old.close()
                except Exception:
                    pass
            self.adapters[agent_id] = new_adapter
        self.agents_config.setdefault("agents", {})[agent_id] = cfg
        if cmd.get("setDefaultWork"):
            self.agents_config["defaultWorkAgent"] = agent_id
        if cmd.get("setDefaultVoice"):
            self.agents_config["defaultVoiceAgent"] = agent_id
        self._ensure_valid_defaults()
        self._save_agents_config()
        self.emit("agent.list", self.list_agents_payload())

    def remove_agent(self, agent_id: str) -> None:
        agents = self.agents_config.get("agents") or {}
        if agent_id not in agents:
            return
        if len(agents) <= 1:
            raise RuntimeError("至少需要保留一个 Agent 后端；如果不需要 Agent，请取消勾选「启用 Agent 交互」。")
        old = self.adapters.pop(agent_id, None)
        if old is not None:
            try:
                old.close()
            except Exception:
                pass
        agents.pop(agent_id, None)
        self._ensure_valid_defaults()
        self._save_agents_config()
        self.emit("agent.list", self.list_agents_payload())

    def set_default_agents(self, work_id: str, voice_id: str) -> None:
        changed = False
        if work_id and work_id in self.adapters and self.agents_config.get("defaultWorkAgent") != work_id:
            self.agents_config["defaultWorkAgent"] = work_id
            changed = True
        if voice_id and voice_id in self.adapters and self.agents_config.get("defaultVoiceAgent") != voice_id:
            self.agents_config["defaultVoiceAgent"] = voice_id
            changed = True
        if changed:
            self._save_agents_config()
        self.emit("agent.list", self.list_agents_payload())

    def reload_agents_config(self) -> None:
        fresh = self._load_or_init_agents_config()
        fresh_agents = fresh.get("agents") or {}
        for existing_id in list(self.adapters.keys()):
            old_cfg = (self.agents_config.get("agents") or {}).get(existing_id)
            if existing_id not in fresh_agents or fresh_agents.get(existing_id) != old_cfg:
                old = self.adapters.pop(existing_id, None)
                if old is not None:
                    try:
                        old.close()
                    except Exception:
                        pass
        self.agents_config = fresh
        for aid, cfg in fresh_agents.items():
            if aid not in self.adapters and isinstance(cfg, dict):
                adapter = self._build_adapter(aid, cfg)
                if adapter is not None:
                    self.adapters[aid] = adapter
        self._ensure_valid_defaults()
        self.emit("agent.list", self.list_agents_payload())

    def _persona_text(self) -> str:
        here = Path(__file__).resolve().parent
        candidates = [
            self.native / "persona.txt",
            here / "knowledge" / "persona.zh-CN.txt",
            here.parent / "knowledge" / "persona.zh-CN.txt",
            self.assets / "ellen" / "persona.zh-CN.txt",
        ]
        for path in candidates:
            if path.is_file():
                try:
                    return path.read_text(encoding="utf-8-sig").strip()
                except OSError:
                    continue
        return ""

    def _build_instructions(self, adapter: AgentAdapter, mode: str) -> str:
        has_mcp = adapter.capabilities.mcp
        if mode == "companion":
            persona = self._persona_text()
            rules = COMPANION_MCP_RULES if has_mcp else COMPANION_FALLBACK_RULES
            return f"{persona}\n\n{rules}".strip()

        # Workspace mode respects user-configured persona level: off / light / full
        level = self.workspace_persona_mode
        if level == "off":
            return WORKSPACE_OFF_MCP_RULES.strip() if has_mcp else ""
        if level == "full":
            persona = self._persona_text()
            return f"{persona}\n\n{WORKSPACE_LIGHT_RULES}".strip()
        # default: "light"
        return WORKSPACE_LIGHT_RULES.strip()

    def _build_context_prefix(self, mode: str, prompt: str) -> str:
        now = datetime.now()
        weekday_zh = ("一", "二", "三", "四", "五", "六", "日")[now.weekday()]
        parts: list[str] = []

        if mode == "companion" or self.workspace_persona_mode == "full":
            state_bits = [f"当前本地时间：{now:%Y-%m-%d} 星期{weekday_zh} {now:%H:%M}"]
            if self.desktop_outfit:
                state_bits.append(f"当前服装：{self.desktop_outfit}")
            if self.desktop_pose:
                state_bits.append(f"当前姿势：{self.desktop_pose}")
            parts.append("[" + "；".join(state_bits) + "]")

            memories = load_l1_memory(self.native)
            if memories:
                lines = [f"- {m['key']}：{m['value']}" for m in memories[-24:]]
                parts.append("[艾莲长期记忆（跨会话共享）]\n" + "\n".join(lines))

            if lore := self.knowledge.retrieve(prompt):
                parts.append("[相关绝区零记忆与背景设定]\n" + lore)

            summaries = load_l2_summaries(self.native, limit=3)
            if summaries:
                parts.append("[近期对话摘要]\n" + "\n".join(f"- {s}" for s in summaries))
        elif self.workspace_persona_mode == "light":
            memories = load_l1_memory(self.native)
            if memories:
                lines = [f"- {m['key']}：{m['value']}" for m in memories[-12:]]
                parts.append("[用户偏好记忆]\n" + "\n".join(lines))

        return "\n".join(parts)

    def _on_reply_delta(self, session_id: str, raw: str, finished: bool) -> None:
        with self._state_lock:
            formatter = self._session_formatters.get(session_id)
            spoken = self._session_spoken.get(session_id, False)
            emitted_actions = self._session_emitted_actions.setdefault(session_id, set())
            aid = self._session_agent.get(session_id, "")
            adapter = self.adapters.get(aid)
            use_inline_fallback = adapter is None or not adapter.capabilities.mcp

        # Fallback inline [act: ...] parsing ONLY for non-MCP backends
        if use_inline_fallback:
            for act in parse_inline_actions(raw):
                key = (act["type"], act["value"])
                if key not in emitted_actions:
                    emitted_actions.add(key)
                    self.emit("pet.action", {"sessionId": session_id, **act})

        if formatter is not None and spoken:
            _, visible, chunks = formatter.feed(raw, finished)
            for text, emotion in chunks:
                self.emit("session.speakChunk", {"sessionId": session_id, "text": text, "emotion": emotion})
        else:
            _, visible = strip_reply_tags(raw, finished)

        if visible:
            live_bubble = clean_for_bubble(UNCLOSED_MD_LINK.sub("", visible) if not finished else visible)
            if live_bubble:
                with self._state_lock:
                    prev_live = getattr(self, "_session_live_bubbles", {}).get(session_id, "")
                    if not hasattr(self, "_session_live_bubbles"):
                        self._session_live_bubbles: dict[str, str] = {}
                    if live_bubble != prev_live:
                        self._session_live_bubbles[session_id] = live_bubble
                        self.emit("session.bubble", {"sessionId": session_id, "text": live_bubble})

    def _on_turn_done(self, session_id: str, state: str, raw_reply: str, error_text: str) -> None:
        with self._state_lock:
            if hasattr(self, "_session_live_bubbles"):
                self._session_live_bubbles.pop(session_id, None)
        if raw_reply:
            emotion, visible = strip_reply_tags(raw_reply, True)
            if visible:
                self.emit(
                    "session.reply",
                    {
                        "sessionId": session_id,
                        "text": visible,
                        "bubble": clean_for_bubble(visible),
                        "emotion": emotion,
                    },
                )
            # Fallback inline [mem: ...] persistence
            for fact in MEMORY_TAG.findall(raw_reply):
                m = re.match(r"^([^:：]{1,20})[:：]\s*(.+)$", fact.strip())
                if m:
                    upsert_l1_memory(self.native, m.group(1), m.group(2), source="fallback", runtime_json=self.runtime_json)
                else:
                    upsert_l1_memory(self.native, "记忆", fact.strip(), source="fallback", runtime_json=self.runtime_json)

    def _resolve_agent(self, agent_id: str | None = None, spoken: bool = False) -> AgentAdapter:
        if agent_id and agent_id in self.adapters:
            return self.adapters[agent_id]
        default_key = "defaultVoiceAgent" if spoken else "defaultWorkAgent"
        default_id = str(self.agents_config.get(default_key) or "")
        if default_id in self.adapters:
            return self.adapters[default_id]
        if self.adapters:
            return next(iter(self.adapters.values()))
        raise RuntimeError("没有可用的 Agent 适配器，请检查 chat/agents.json。")

    def list_agents_payload(self) -> dict[str, Any]:
        items = []
        for aid, adapter in self.adapters.items():
            raw_cmd = adapter.config.get("command")
            if isinstance(raw_cmd, list):
                args = [str(arg) for arg in raw_cmd]
                cmd_str = subprocess.list2cmdline(args) if sys.platform == "win32" else shlex.join(args)
            else:
                cmd_str = str(raw_cmd or "")
            cached_opts = getattr(adapter, "_cached_options", None) or {}
            items.append({
                "id": aid,
                "label": adapter.label,
                "type": str(adapter.config.get("type") or ""),
                "preset": str(adapter.config.get("preset") or ""),
                "model": str(adapter.config.get("model") or ""),
                "reasoningEffort": str(adapter.config.get("reasoningEffort") or ""),
                "permissionMode": str(adapter.config.get("permissionMode") or ""),
                "executable": str(adapter.config.get("executable") or ""),
                "command": cmd_str,
                "injectMcp": bool(adapter.config.get("injectMcp", True)),
                "openUrlTemplate": str(adapter.config.get("openUrlTemplate") or ""),
                "modelOptions": cached_opts.get("models") or [],
                "effortOptions": cached_opts.get("efforts") or [],
                "permissionOptions": cached_opts.get("permissions") or [],
                "defaultModel": str(cached_opts.get("defaultModel") or ""),
                "defaultEffort": str(cached_opts.get("defaultEffort") or ""),
                "defaultPermission": str(cached_opts.get("defaultPermission") or ""),
                "capabilities": adapter.capabilities.to_dict(),
                "pid": adapter.process_pid(),
            })
        return {
            "agents": items,
            "defaultWorkAgent": str(self.agents_config.get("defaultWorkAgent") or (items[0]["id"] if items else "")),
            "defaultVoiceAgent": str(self.agents_config.get("defaultVoiceAgent") or (items[0]["id"] if items else "")),
            "workspacePersonaMode": self.workspace_persona_mode,
            "detected": self._detect_installed_agents(),
        }

    def handle_command(self, cmd: dict[str, Any]) -> None:
        op = str(cmd.get("op") or "").strip()
        if op == "agent.list":
            self.emit("agent.list", self.list_agents_payload())
            return
        if op == "agent.upsert":
            self.upsert_agent(cmd)
            return
        if op == "agent.remove":
            self.remove_agent(str(cmd.get("id") or "").strip())
            return
        if op == "agent.setDefaults":
            self.set_default_agents(
                str(cmd.get("defaultWorkAgent") or "").strip(),
                str(cmd.get("defaultVoiceAgent") or "").strip(),
            )
            return
        if op == "agent.reload":
            self.reload_agents_config()
            return
        if op == "agent.probeOptions":
            aid = str(cmd.get("id") or "").strip()
            if aid not in self.adapters:
                self.emit("agent.options", {"id": aid, "models": [], "efforts": [], "error": f"找不到后端：{aid}"})
                return
            adapter = self.adapters[aid]

            def _do_probe() -> None:
                try:
                    opts = adapter.probe_options()
                    self.emit(
                        "agent.options",
                        {
                            "id": aid,
                            "models": opts.get("models") or [],
                            "efforts": opts.get("efforts") or [],
                            "permissions": opts.get("permissions") or [],
                            "defaultModel": str(opts.get("defaultModel") or ""),
                            "defaultEffort": str(opts.get("defaultEffort") or ""),
                            "defaultPermission": str(opts.get("defaultPermission") or ""),
                        },
                    )
                except Exception as exc:
                    self.emit("agent.options", {"id": aid, "models": [], "efforts": [], "error": str(exc)})

            self._executor.submit(_do_probe)
            return
        if op == "config.update":
            if mode := str(cmd.get("workspacePersonaMode") or "").strip().lower():
                if mode in ("off", "light", "full"):
                    self.workspace_persona_mode = mode
            if "outfit" in cmd:
                self.desktop_outfit = str(cmd.get("outfit") or "")
            if "pose" in cmd:
                self.desktop_pose = str(cmd.get("pose") or "")
            if runtime := str(cmd.get("runtimeJson") or "").strip():
                self.runtime_json = Path(runtime)
                for adapter in self.adapters.values():
                    adapter.runtime_json = self.runtime_json
            return
        if op in ("session.start", "session.resume", "session.send"):
            session_id = str(cmd.get("sessionId") or "")
            prompt = str(cmd.get("prompt") or "").strip()
            if not session_id or not prompt:
                self.emit("host.error", {"sessionId": session_id, "text": "缺少 sessionId 或 prompt。"})
                return
            spoken = bool(cmd.get("spoken", False))
            mode = str(cmd.get("mode") or ("workspace" if cmd.get("workspace") else "companion"))
            if mode not in ("companion", "workspace"):
                mode = "companion"
            agent_id = str(cmd.get("agentId") or "") or self._session_agent.get(session_id, "")
            adapter = self._resolve_agent(agent_id, spoken=spoken)

            ws_raw = str(cmd.get("workspace") or "").strip()
            if mode == "workspace" and ws_raw:
                workspace = Path(ws_raw).resolve()
                if not workspace.is_dir():
                    self.emit("session.status", {"sessionId": session_id, "state": "failed", "text": f"目录不存在：{ws_raw}"})
                    return
            else:
                workspace = (self.native / "work" / "quick-chat").resolve()
                workspace.mkdir(parents=True, exist_ok=True)

            external_id = str(cmd.get("externalId") or "").strip() or None
            with self._state_lock:
                self._session_agent[session_id] = adapter.agent_id
                self._session_spoken[session_id] = spoken
                self._session_formatters[session_id] = SpeechFormatter()
                self._session_emitted_actions[session_id] = set()

            instructions = self._build_instructions(adapter, mode)
            context_prefix = self._build_context_prefix(mode, prompt)
            self._executor.submit(
                adapter.start_or_resume_turn,
                session_id,
                prompt,
                workspace,
                mode,
                instructions,
                context_prefix,
                external_id,
                spoken,
            )
            return
        if op == "session.steer":
            session_id = str(cmd.get("sessionId") or "")
            prompt = str(cmd.get("prompt") or "").strip()
            aid = self._session_agent.get(session_id) or str(cmd.get("agentId") or "")
            if aid not in self.adapters:
                self.emit("session.steerRejected", {"sessionId": session_id, "text": "找不到活动会话。", "prompt": prompt})
                return
            if "spoken" in cmd:
                with self._state_lock:
                    self._session_spoken[session_id] = bool(cmd["spoken"])
                    self._session_formatters[session_id] = SpeechFormatter()
            self._executor.submit(self.adapters[aid].steer, session_id, prompt, "")
            return
        if op == "session.interrupt":
            session_id = str(cmd.get("sessionId") or "")
            aid = self._session_agent.get(session_id) or str(cmd.get("agentId") or "")
            if aid in self.adapters:
                self._executor.submit(self.adapters[aid].interrupt, session_id)
            return
        if op == "approval.resolve":
            session_id = str(cmd.get("sessionId") or "")
            aid = self._session_agent.get(session_id) or str(cmd.get("agentId") or "")
            if aid in self.adapters:
                self._executor.submit(
                    self.adapters[aid].resolve_approval,
                    session_id,
                    cmd.get("id"),
                    str(cmd.get("decision") or "decline"),
                )
            return
        if op == "session.listRemote":
            aid = str(cmd.get("agentId") or "")
            adapter = self._resolve_agent(aid)
            limit = int(cmd.get("limit", 20))

            def _do_list() -> None:
                try:
                    sessions = adapter.list_remote(limit)
                    self.emit("session.remoteList", {"agentId": adapter.agent_id, "sessions": sessions})
                except Exception as exc:
                    self.emit("host.error", {"text": str(exc)})

            self._executor.submit(_do_list)
            return
        if op == "host.ping":
            pids = {aid: ad.process_pid() for aid, ad in self.adapters.items()}
            self.emit("host.pong", {"pids": pids})
            return

    def close(self) -> None:
        for adapter in self.adapters.values():
            try:
                adapter.close()
            except Exception:
                pass
        self._executor.shutdown(wait=False)


def main() -> None:
    parser = argparse.ArgumentParser(description="Ellen persistent generic Agent Host")
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--assets", type=Path, default=Path("."))
    parser.add_argument("--runtime", type=Path, default=None)
    parser.add_argument("--worker", choices=["host", "recognize", "speak"], default="host")
    args = parser.parse_args()

    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8")

    if args.worker in ("recognize", "speak"):
        first = sys.stdin.readline()
        if not first:
            return
        cmd = json.loads(first)
        if args.worker == "recognize":
            run_recognize_worker(args.native, cmd)
        else:
            run_speak_worker(args.native, cmd)
        return

    # Also support legacy first-line op="recognize" / op="speak" dispatch seamlessly
    host = AgentHost(args.native, args.assets, args.runtime)
    host.emit("host.ready", host.list_agents_payload())
    try:
        for raw in sys.stdin:
            line = raw.strip()
            if not line:
                continue
            try:
                cmd = json.loads(line)
            except json.JSONDecodeError:
                continue
            if not isinstance(cmd, dict):
                continue
            if cmd.get("op") == "close":
                break
            try:
                host.handle_command(cmd)
            except Exception as exc:
                host.emit("host.error", {"text": str(exc)})
    finally:
        host.close()


if __name__ == "__main__":
    main()

"""Line-delimited JSON bridge for Ellen's conversation and local speech workers."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from datetime import datetime
import json
import os
from pathlib import Path
import re
import sys
import threading
import time

from chat_backends import BACKENDS, Cancelled, ChatBackend, ChatTurn, LineProcess


MEMORY = re.compile(r"\[\s*(?:mem|memory|记忆)\s*[:：]\s*([^\]\r\n]+)\]", re.I)
ACTION = re.compile(r"\[\s*(?:act|action|动作)\s*[:：]\s*([^\]\r\n]+)\]", re.I)
EMOTION_ALIASES = {
    "calm": "calm",
    "normal": "calm",
    "neutral": "calm",
    "平静": "calm",
    "日常": "calm",
    "lazy": "lazy",
    "sleepy": "lazy",
    "tired": "lazy",
    "慵懒": "lazy",
    "犯困": "lazy",
    "happy": "happy",
    "joy": "happy",
    "sweet": "happy",
    "开心": "happy",
    "愉快": "happy",
    "tsundere": "tsundere",
    "annoyed": "tsundere",
    "complain": "tsundere",
    "傲娇": "tsundere",
    "吐槽": "tsundere",
    "嫌麻烦": "tsundere",
    "serious": "serious",
    "work": "serious",
    "reliable": "serious",
    "认真": "serious",
    "严肃": "serious",
}
_EMOTION_NAMES = "|".join(re.escape(name) for name in sorted(EMOTION_ALIASES, key=len, reverse=True))
EMOTION = re.compile(rf"\[[ \t]*({_EMOTION_NAMES})[ \t]*\](?!\()", re.I)
SOURCE = re.compile(r"\[来源\]|【来源】|(?:^|\n)来源[:：]", re.M)
CITATION = re.compile(r"\ue200[^\ue201]*\ue201")
SENTENCE = re.compile(r"[。！？!?；;\n]+|\.(?=\s|$)|…{2,}")
MEMORY_MARKERS = ("记住", "记一下", "别忘了", "暗号", "叫我", "称呼我", "以后",
                  "我喜欢", "我不喜欢", "我不吃", "我不喝", "习惯", "约定")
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
ACTION_CLASSROOM_MAP = {
    "on": "on", "true": "on", "open": "on", "开启": "on", "打开": "on", "开": "on",
    "off": "off", "false": "off", "close": "off", "关闭": "off", "关": "off", "透明": "off",
}
ROLE_RULES = """
只参与艾莲的桌宠角色对话。当前服装、姿势、教室背景和玩家称呼以本轮应用状态为准，称呼可以自然省略。
回复开头使用一个情绪标签 [calm]、[lazy]、[happy]、[tsundere] 或 [serious]（仅在开头使用一次，不要在后续段落重复），然后直接输出适合朗读的简短台词。
当本轮提供了 [相关绝区零记忆与背景设定] 时，用艾莲第一人称自然带出，不要像百科词条一样背诵。
当且仅当用户明确要求你换服装、切换动作/姿势或开关教室背景时，在回复末尾附加对应的不可见动作标签（可附加多个），否则绝不输出动作标签：
- 换装：[act: outfit=school]（校服）或 [act: outfit=maid]（女仆装）
- 动作：[act: motion=seated]（坐下休息）、[act: motion=stand]（站起来）、[act: motion=campus]（城市站立）、[act: motion=relaxed]（抱臂放松）、[act: motion=thinking]（托腮思考）、[act: motion=curious]（抬手轻动）、[act: motion=auto]（自动轮播）
- 教室背景：[act: classroom=on]（打开教室背景）或 [act: classroom=off]（关闭教室背景/恢复透明桌宠）
若用户只是闲聊提到或明确说“别换/不要动”，不要输出 [act: ...]。
只有网页搜索开关开启且用户在本轮明确要求联网时才可搜索。来源链接置于回复末尾的 [来源] 之后。
禁止命令、文件、MCP、委派等非对话操作。仅用户明确表达长期偏好或约定时，可在末尾附加 [mem: 简洁事实]。
"""


def parse_actions(raw: str) -> list[tuple[str, str]]:
    found = []
    seen = set()
    for body in ACTION.findall(raw or ""):
        for part in re.split(r"[,，;；]+", body):
            token = part.strip()
            if not token:
                continue
            item = None
            if "=" in token or ":" in token or "：" in token:
                k, v = re.split(r"[=:：]", token, maxsplit=1)
                k = k.strip().lower()
                v = v.strip().lower()
                if k in ("outfit", "服装", "换装", "衣服") and v in ACTION_OUTFIT_MAP:
                    item = ("outfit", ACTION_OUTFIT_MAP[v])
                elif k in ("motion", "pose", "动作", "姿势") and v in ACTION_MOTION_MAP:
                    item = ("motion", ACTION_MOTION_MAP[v])
                elif k in ("classroom", "background", "bg", "教室", "背景") and v in ACTION_CLASSROOM_MAP:
                    item = ("classroom", ACTION_CLASSROOM_MAP[v])
            else:
                v = token.lower()
                if v in ACTION_OUTFIT_MAP:
                    item = ("outfit", ACTION_OUTFIT_MAP[v])
                elif v in ACTION_MOTION_MAP:
                    item = ("motion", ACTION_MOTION_MAP[v])
            if item and item not in seen:
                seen.add(item)
                found.append(item)
    return found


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
        files = []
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
        cards = []
        current_title = ""
        current_lines = []

        def flush():
            if not current_title or not current_lines:
                return
            keywords = []
            body_lines = []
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

    def _reload_if_needed(self):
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

    def retrieve(self, query: str, recent_messages: list[dict] = (), max_cards: int = 4, max_chars: int = 1100) -> str:
        self._reload_if_needed()
        if not self._cards:
            return ""
        q_low = (query or "").lower()
        r_low = " ".join(
            str(m.get("content", "")) for m in (recent_messages[-2:] if recent_messages else ())
        ).lower()
        scored = []
        for idx, card in enumerate(self._cards):
            score = 0
            for kw in card.keywords:
                weight = max(1, min(len(kw), 5))
                if kw in q_low:
                    score += 3 * weight
                elif r_low and kw in r_low:
                    score += 1 * weight
            if score > 0:
                scored.append((score, -idx, card))
        if not scored:
            return ""
        scored.sort(reverse=True)
        chosen = []
        total_chars = 0
        for _, _, card in scored[:max_cards]:
            block = f"【{card.title}】\n{card.body}"
            if chosen and total_chars + len(block) > max_chars:
                continue
            chosen.append(block)
            total_chars += len(block)
        return "\n".join(chosen)


def read_profile(native, relative, default):
    if native is not None and (path := native / relative).is_file():
        return json.loads(path.read_text(encoding="utf-8-sig"))
    return default


def save_profile(root, relative, data):
    path = root / relative
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(f".{os.getpid()}.tmp")
    try:
        temporary.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def _compile_tag_strippers(pattern: re.Pattern) -> tuple[re.Pattern, re.Pattern]:
    expr = pattern.pattern
    standalone = re.compile(
        rf"(?m)^[ \t]*(?:{expr})(?:[ \t]*(?:{expr}))*[ \t]*(?:\r?\n|$)",
        pattern.flags,
    )
    inline = re.compile(
        rf"[ \t]*(?:{expr})(?:[ \t]*(?:{expr}))*[ \t]*",
        pattern.flags,
    )
    return standalone, inline


_MEMORY_STRIPPERS = _compile_tag_strippers(MEMORY)
_ACTION_STRIPPERS = _compile_tag_strippers(ACTION)
_EMOTION_STRIPPERS = _compile_tag_strippers(EMOTION)


def _strip_tags(text: str, strippers: tuple[re.Pattern, re.Pattern]) -> str:
    standalone, inline = strippers
    text = standalone.sub("", text)

    def replace_inline(match: re.Match) -> str:
        start, end = match.span()
        if start == 0 or text[start - 1] in "\r\n":
            return ""
        if end == len(text) or text[end] in "\r\n":
            return ""
        raw_chunk = match.group(0)
        had_space = raw_chunk[0] in " \t" or raw_chunk[-1] in " \t"
        before = text[start - 1]
        after = text[end]
        if (
            had_space
            and before.isascii()
            and after.isascii()
            and (before.isalnum() or before in ",.!?;:)]}\"'")
            and (after.isalnum() or after in "([{\"'$")
        ):
            return " "
        return ""

    return inline.sub(replace_inline, text)


def reply_text(raw, finished=False):
    visible = CITATION.sub("", raw or "").split("\ue200", 1)[0]
    visible = _strip_tags(visible, _MEMORY_STRIPPERS)
    visible = _strip_tags(visible, _ACTION_STRIPPERS)
    if not finished:
        last_open = visible.rfind("[")
        if last_open > visible.rfind("]") and "\n" not in visible[last_open:] and "\r" not in visible[last_open:]:
            visible = visible[:last_open]
    match = EMOTION.search(visible)
    emotion = EMOTION_ALIASES.get(match.group(1).lower(), "calm") if match else "calm"
    visible = _strip_tags(visible, _EMOTION_STRIPPERS)
    return emotion, visible.strip()


class ReplyStream:
    def __init__(self):
        self.raw = ""
        self.spoken = 0
        self.visible = ""

    def update(self, raw, finished=False):
        self.raw = raw
        emotion, self.visible = reply_text(raw, finished)
        body = SOURCE.split(self.visible, maxsplit=1)[0].rstrip()
        # Links, including cited Markdown URLs, are for the panel only.
        body = re.sub(r"\[([^\]]+)\]\(https?://[^)]+\)|https?://[^\s）)]+", r"\1", body)
        sentences = []
        for match in SENTENCE.finditer(body, self.spoken):
            text = body[self.spoken:match.end()].strip()
            if not text.strip("。！？!?；;.… \t\n"):
                continue
            self.spoken = match.end()
            sentences.append(text)
        if finished and (tail := body[self.spoken:].strip()):
            sentences.append(tail)
            self.spoken = len(body)
        return emotion, self.visible, sentences


class Tts:
    def __init__(self, assets, config):
        self.assets = assets
        self.config = config
        self.worker = None

    def close(self):
        if self.worker:
            self.worker.close()
        self.worker = None

    def prepare(self):
        if self.worker and self.worker.process.poll() is None:
            return
        self.close()
        bundled = Path(__file__).resolve().with_name("tts_server.py")
        script = self.config.get("scriptPath") or bundled
        command = [self.config.get("pythonExecutable") or sys.executable, script, "--stdio"]
        self.worker = LineProcess(command, self.assets)
        if not self.worker.read(time.monotonic() + 30).startswith("READY:"):
            self.close()
            raise RuntimeError("无法初始化朗读服务。")

    def request(self, **fields):
        try:
            self.prepare()
            payload = {key: self.config[key] for key in (
                "backend", "voice", "rate", "timeoutSeconds", "gptSovitsUrl",
                "gptSovitsRoot", "gptSovitsConfig", "emotionRefsPath",
                "refAudioPath", "promptText", "promptLang",
            ) if key in self.config}
            self.worker.send({**payload, **fields})
            result = json.loads(self.worker.read(time.monotonic() + int(self.config.get("timeoutSeconds", 45))))
            if not result.get("ok"):
                raise RuntimeError(result.get("error", "朗读合成失败。"))
            return result
        except (TimeoutError, OSError):
            self.close()
            raise

    def synthesize(self, text, emotion):
        return self.request(text=text, emotion=emotion)["wavBase64"]


class Stt:
    def __init__(self, assets, config):
        self.assets = assets
        self.config = config
        self.worker = None

    def close(self):
        if self.worker:
            self.worker.close()
        self.worker = None

    def transcribe(self, wav, cancelled):
        try:
            if cancelled.is_set():
                raise Cancelled()
            if not self.worker or self.worker.process.poll() is not None:
                self.close()
                python = self.config.get("pythonExecutable") or sys.executable
                bundled = Path(__file__).resolve().with_name("stt_server.py")
                script = self.config.get("scriptPath") or bundled
                cache = self.config.get("downloadRoot") or None
                command = [python, script, "--model", self.config.get("model") or "small",
                           "--device", self.config.get("device") or "cpu",
                           "--compute-type", self.config.get("computeType") or "int8"]
                if cache:
                    command.extend(["--download-root", cache])
                self.worker = LineProcess(command, self.assets)
                if self.worker.read(time.monotonic() + 120, cancelled) != "READY":
                    raise RuntimeError("语音识别服务启动失败。")
            if cancelled.is_set():
                raise Cancelled()
            self.worker.send({"wavPath": wav})
            result = json.loads(self.worker.read(time.monotonic() + 60, cancelled))
            if not result.get("ok"):
                raise RuntimeError(result.get("error", "语音识别失败。"))
            return result.get("text", "").strip()
        except Exception:
            self.close()
            raise


def voice_mode(config):
    return "confirm" if config.get("requireConfirmation", False) else "direct"


@dataclass
class Work:
    id: int
    cancelled: threading.Event = field(default_factory=threading.Event)
    mute: threading.Event = field(default_factory=threading.Event)


class Bridge:
    def __init__(self, native, assets):
        self.native = native
        self.assets = assets
        self.config = self.load("config.json", {})
        self.tts_config = self.load("tts.json", {})
        self.stt_config = self.load("stt.json", {})
        self.history = self.load("history.json", {"sessionId": "", "messages": [], "contextStartIndex": 0})
        self.memory = self.load("memory.json", {"items": []})
        self.ui = self.load("chat-ui.json", {})
        self.providers_config = self.load("provider.json", {})
        raw_provider = self.providers_config.get("provider", "dsh")
        self.provider = "dsh" if raw_provider == "deepseek" else raw_provider
        if self.provider not in BACKENDS:
            raise ValueError(f"未知的聊天后端：{self.provider}")
        self.provider_options = (
            self.providers_config.get("providers", {}).get(self.provider)
            or self.providers_config.get("providers", {}).get(raw_provider)
            or {}
        )
        self.lock = threading.RLock()
        self.output = threading.Lock()
        self.active = self.latest = None
        self.backend: ChatBackend = BACKENDS[self.provider](native / "CodexChat")
        self.tts = Tts(assets, self.tts_config)
        self.stt = Stt(assets, self.stt_config)
        here = Path(__file__).resolve().parent
        kb_roots = [here / "knowledge", here.parent / "knowledge", assets / "knowledge"]
        if native is not None:
            kb_roots.append(native / "CodexChat/knowledge")
        self.knowledge = KnowledgeBase(kb_roots)
        self.recordings = {}
        self.chat_queue = ThreadPoolExecutor(max_workers=1)
        self.speech_queue = ThreadPoolExecutor(max_workers=1)
        self.stt_queue = ThreadPoolExecutor(max_workers=1)
        self.warmed = False
        self.tts_warmup_queued = False

    def load(self, name, default):
        return read_profile(self.native, "CodexChat/" + name, default)

    def save(self, name, data):
        save_profile(self.native, "CodexChat/" + name, data)

    def emit(self, kind, **data):
        with self.output:
            print(json.dumps({"kind": kind, **data}, ensure_ascii=False, separators=(",", ":")), flush=True)

    def backend_options(self, config):
        options = config.copy() if self.provider == "codex" else {"timeoutSeconds": config.get("timeoutSeconds", 120)}
        options.update(self.provider_options)
        options["model"] = self.provider_model(self.provider)
        options["webSearchEnabled"] = self.backend.supports_web_search and config.get("webSearchEnabled", True)
        return options

    def provider_model(self, name=None):
        target = name or self.provider
        providers = self.providers_config.get("providers")
        if isinstance(providers, dict):
            entry = providers.get(target)
            if isinstance(entry, dict) and str(entry.get("model", "")).strip():
                return str(entry["model"]).strip()
            if target == "dsh":
                legacy = providers.get("deepseek")
                if isinstance(legacy, dict) and str(legacy.get("model", "")).strip():
                    return str(legacy["model"]).strip()
        if target == "codex":
            return str(self.config.get("model") or "").strip() or "gpt-6.2-sol"
        return "deepseek-flash"

    def apply_provider_update(self, next_provider=None, next_model=None, provider_models=None):
        providers = self.providers_config.setdefault("providers", {})
        if not isinstance(providers, dict):
            providers = self.providers_config["providers"] = {}
        changed = False
        reconfigure_active = False

        if isinstance(provider_models, dict):
            for key in ("dsh", "codex"):
                if key in provider_models:
                    val = str(provider_models[key] or "").strip()
                    if not val:
                        continue
                    entry = providers.setdefault(key, {})
                    if not isinstance(entry, dict):
                        entry = providers[key] = {}
                    if key == "dsh" and "apiKeyEnv" not in entry:
                        entry["apiKeyEnv"] = "DEEPSEEK_API_KEY"
                    if entry.get("model") != val:
                        entry["model"] = val
                        changed = True
                        if key == self.provider:
                            reconfigure_active = True

        target_provider = self.provider
        if next_provider is not None:
            cand = "dsh" if next_provider == "deepseek" else str(next_provider)
            if cand not in BACKENDS:
                raise ValueError(f"未知的聊天后端：{cand}")
            target_provider = cand

        if next_model is not None:
            val = str(next_model or "").strip()
            if val:
                entry = providers.setdefault(target_provider, {})
                if not isinstance(entry, dict):
                    entry = providers[target_provider] = {}
                if target_provider == "dsh" and "apiKeyEnv" not in entry:
                    entry["apiKeyEnv"] = "DEEPSEEK_API_KEY"
                if entry.get("model") != val:
                    entry["model"] = val
                    changed = True
                    if target_provider == self.provider:
                        reconfigure_active = True

        provider_switched = target_provider != self.provider
        if provider_switched:
            old_backend = self.backend
            self.chat_queue.submit(old_backend.close)
            self.provider = target_provider
            self.providers_config["provider"] = self.provider
            self.provider_options = providers.get(self.provider, {})
            self.backend = BACKENDS[self.provider](self.native / "CodexChat")
            self.warmed = False
            self.history.update(sessionId="", sessionProvider=self.provider)
            self.save("history.json", self.history)
            changed = True
        elif reconfigure_active:
            self.provider_options = providers.get(self.provider, {})
            self.chat_queue.submit(self.backend.close)
            self.warmed = False
            self.history.update(sessionId="", sessionProvider=self.provider)
            self.save("history.json", self.history)

        if changed:
            self.save("provider.json", self.providers_config)

    def state(self, **data):
        messages = [{**message, "content": reply_text(message["content"], True)[1]}
                    if message.get("role") == "assistant" else message for message in self.history["messages"]]
        self.emit("state", messages=messages, memory=self.memory["items"], provider=self.provider,
                  model=self.provider_model(),
                  providerModels={"dsh": self.provider_model("dsh"), "codex": self.provider_model("codex")},
                  playerName=self.config.get("playerName", "绳匠") or "绳匠",
                  webSearch=self.backend_options(self.config)["webSearchEnabled"],
                  webSearchAvailable=self.backend.supports_web_search, tts=self.tts_config.get("enabled", True),
                  voiceMode=voice_mode(self.stt_config), ui=self.ui, **data)

    def instructions(self):
        here = Path(__file__).resolve().parent
        candidates = [
            self.native / "persona.txt" if self.native else None,
            here / "knowledge/persona.zh-CN.txt",
            here.parent / "knowledge/persona.zh-CN.txt",
            self.assets / "ellen/persona.zh-CN.txt",
        ]
        path = next((p for p in candidates if p is not None and p.is_file()), candidates[1])
        return path.read_text(encoding="utf-8-sig") + "\n" + ROLE_RULES

    def update_memory(self, query, raw):
        facts = MEMORY.findall(raw)
        explicit = any(marker in query for marker in MEMORY_MARKERS) and (
            query.startswith(("记住", "帮我记")) or not (
                query.endswith(("?", "？", "吗", "么")) or "是什么" in query or "还记得" in query
            )
        )
        if not explicit:
            return
        if not facts and 4 <= len(query) <= 100:
            code = re.search(r"暗号是([^，,。！!\n]+)", query)
            facts = ["暗号：" + code.group(1).strip()] if code else [query.rstrip("。！! ")]
        items = self.memory["items"][:]
        for fact in facts:
            fact = " ".join(fact.split())[:120]
            if not fact or fact in items:
                continue
            key = re.match(r"^([^:：]{1,12})[:：]", fact)
            if key:
                items = [old for old in items if not old.startswith((key[1] + ":", key[1] + "："))]
            items.append(fact)
        items = items[-24:]
        if items != self.memory["items"]:
            self.save("memory.json", {"items": items})
            self.memory["items"] = items

    def speak(self, work, text, emotion):
        if work.mute.is_set() or work.cancelled.is_set():
            return
        try:
            audio = self.tts.synthesize(text, emotion)
            if not work.mute.is_set() and not work.cancelled.is_set():
                self.emit("audio", id=work.id, wav=audio)
        except Exception as exc:
            if not work.mute.is_set():
                self.emit("speechError", id=work.id, message=str(exc))

    def prewarm(self, worker, *args):
        try:
            worker.prepare(*args)
        except Exception:
            worker.close()

    def prewarm_speech(self):
        started = time.monotonic()
        try:
            self.tts.request(op="prewarm")
        except Exception as exc:
            self.tts.close()
            self.emit("speechWarmup", error=str(exc))
            return
        self.emit("speechWarmup", elapsedMs=round((time.monotonic() - started) * 1000))

    def recognize(self, request, cancelled):
        ident = request["id"]
        response = {"id": ident}
        try:
            text = self.stt.transcribe(request["wav"], cancelled)
            response["cancelled"] = cancelled.is_set()
            if not response["cancelled"]:
                response["text"] = text
        except Cancelled:
            response["cancelled"] = True
        except Exception as exc:
            response["error"] = str(exc)
        finally:
            with self.lock:
                self.recordings.pop(ident, None)
            self.emit("transcript", **response)

    def chat(self, work, query, outfit, config, allow_speech, pose="", classroom=None):
        stream = ReplyStream()
        attempted = False
        emitted_actions = set()

        def output(raw, finished=False):
            if work.cancelled.is_set():
                raise Cancelled()
            emotion, visible, sentences = stream.update(raw, finished)
            self.emit("delta", id=work.id, text=visible)
            new_actions = []
            for kind, val in parse_actions(raw):
                if (kind, val) not in emitted_actions:
                    emitted_actions.add((kind, val))
                    new_actions.append({"type": kind, "value": val})
            if new_actions:
                self.emit("action", id=work.id, actions=new_actions)
            if allow_speech and not work.mute.is_set():
                for sentence in sentences:
                    self.speech_queue.submit(self.speak, work, sentence, emotion)

        try:
            with self.lock:
                same_provider = self.history.get("sessionProvider", "codex") == self.provider
                session = (self.history.get("sessionId") or "") if same_provider else ""
                messages = self.history["messages"][self.history.get("contextStartIndex", 0):]
                facts = self.memory["items"][:]
            options = self.backend_options(config)
            now = datetime.now()
            weekday_zh = ("一", "二", "三", "四", "五", "六", "日")[now.weekday()]
            state_parts = [f"当前服装：{outfit}"]
            if pose:
                state_parts.append(f"当前动作：{pose}")
            if classroom is not None:
                state_parts.append(f"教室背景：{'开启' if classroom else '关闭'}")
            state_parts.append(f"玩家称呼：{json.dumps(config.get('playerName') or '绳匠', ensure_ascii=False)}")
            context = (
                f"[当前本地时间：{now:%Y-%m-%d} 星期{weekday_zh} {now:%H:%M}]\n"
                f"[{'；'.join(state_parts)}]\n"
                f"[网页搜索：{'仅用户本轮明确要求时允许' if options['webSearchEnabled'] else '关闭'}]\n"
            )
            if facts:
                context += "[已记住的偏好与约定]\n" + "\n".join("- " + item for item in facts) + "\n"
            if lore := self.knowledge.retrieve(query, messages):
                context += "[相关绝区零记忆与背景设定]\n" + lore + "\n"
            turn = ChatTurn(self.instructions(), messages, context, query, session)
            attempted = True
            reply = self.backend.reply(turn, options, work.cancelled, output)
            raw = reply.text
            with self.lock:
                if work.cancelled.is_set():
                    raise Cancelled()
                _, visible = reply_text(raw, True)
                if not visible:
                    raise RuntimeError("聊天后端未返回台词。")
                self.update_memory(query, raw)
                cleaned = visible
                next_history = {**self.history, "sessionId": reply.session_id, "sessionProvider": self.provider,
                                "messages": self.history["messages"] + [
                    {"role": "user", "content": query}, {"role": "assistant", "content": cleaned},
                ]}
                self.save("history.json", next_history)
                self.history = next_history
                output(raw, True)
                if self.active is work:
                    self.active = None
                self.state(id=work.id, finished=True)
        except Exception as exc:
            work.mute.set()
            with self.lock:
                if attempted:
                    self.backend.close()
                    if self.history.get("sessionProvider", "codex") == self.provider and self.history.get("sessionId"):
                        self.history["sessionId"] = ""
                        try:
                            self.save("history.json", self.history)
                        except OSError as save_error:
                            self.emit("error", id=work.id, message=str(save_error))
                if not isinstance(exc, Cancelled):
                    self.emit("error", id=work.id, message=str(exc))
        finally:
            with self.lock:
                if self.active is work:
                    self.active = None
            self.speech_queue.submit(self.emit, "audioEnd", id=work.id)

    def dispatch(self, request):
        with self.lock:
            op = request["op"]
            if ((op == "warmSpeech") or (op == "open" and request.get("warmSpeech", False))) and \
                    self.tts_config.get("enabled", True) and not self.tts_warmup_queued:
                self.tts_warmup_queued = True
                self.speech_queue.submit(self.prewarm_speech)
            if op == "warmSpeech":
                return
            if op == "open":
                self.state()
                if not self.warmed:
                    self.warmed = True
                    if self.provider == "dsh":
                        self.chat_queue.submit(self.prewarm, self.backend, self.backend_options(self.config), self.instructions())
                    else:
                        self.chat_queue.submit(self.prewarm, self.backend, self.backend_options(self.config))
            elif op == "send":
                if self.active and not self.active.cancelled.is_set():
                    raise RuntimeError("艾莲正在回复。")
                if self.latest:
                    self.latest.mute.set()
                self.active = self.latest = Work(request["id"])
                allow_speech = bool(request.get("tts", True)) and bool(self.tts_config.get("enabled", True))
                self.chat_queue.submit(self.chat, self.active, request["text"], request["outfit"],
                                       self.config.copy(), allow_speech,
                                       str(request.get("pose", "")), request.get("classroom"))
            elif op in ("stop", "mute"):
                if self.latest:
                    self.latest.mute.set()
                if op == "stop" and self.active:
                    self.active.cancelled.set()
            elif op == "provider":
                if self.active:
                    raise RuntimeError("等艾莲回复完再切换后端或模型。")
                self.apply_provider_update(
                    request.get("provider"),
                    request.get("model"),
                    request.get("providerModels"),
                )
                self.state()
            elif op == "voiceMode":
                mode = request.get("voiceMode", "direct")
                if mode not in ("direct", "confirm", "background", "panel"):
                    raise ValueError("未知的语音发送模式。")
                self.stt_config.update(backgroundMode=True, requireConfirmation=(mode == "confirm"))
                self.save("stt.json", self.stt_config)
                self.state()
            elif op == "prefs":
                if self.active:
                    raise RuntimeError("等艾莲回复完再修改设置。")
                if "provider" in request or "model" in request or "providerModels" in request:
                    self.apply_provider_update(
                        request.get("provider"),
                        request.get("model"),
                        request.get("providerModels"),
                    )
                if self.backend.supports_web_search:
                    enabled = bool(request["webSearch"])
                    if self.config.get("webSearchEnabled", True) != enabled:
                        self.chat_queue.submit(self.backend.close)
                    self.config["webSearchEnabled"] = enabled
                self.config["playerName"] = request["playerName"].strip() or "绳匠"
                self.tts_config["enabled"] = bool(request["tts"])
                if not self.tts_config["enabled"] and self.latest:
                    self.latest.mute.set()
                self.save("config.json", self.config)
                self.save("tts.json", self.tts_config)
                if "voiceMode" in request:
                    mode = request["voiceMode"]
                    if mode not in ("direct", "confirm", "background", "panel"):
                        raise ValueError("未知的语音发送模式。")
                    self.stt_config.update(backgroundMode=True, requireConfirmation=(mode == "confirm"))
                    self.save("stt.json", self.stt_config)
                self.state()
            elif op == "forget":
                if self.active:
                    raise RuntimeError("等艾莲回复完再修改记忆。")
                self.memory["items"].remove(request["fact"])
                self.save("memory.json", self.memory)
                self.history.update(sessionId="", contextStartIndex=len(self.history["messages"]))
                self.save("history.json", self.history)
                self.state()
            elif op == "deleteMessages":
                if self.active:
                    raise RuntimeError("等艾莲回复完再管理聊天记录。")
                raw_indices = request.get("indices", [])
                total = len(self.history["messages"])
                to_delete = {int(i) for i in raw_indices if isinstance(i, int) and 0 <= i < total}
                if to_delete:
                    old_start = int(self.history.get("contextStartIndex", 0))
                    removed_before = sum(1 for i in to_delete if i < old_start)
                    remaining = [m for idx, m in enumerate(self.history["messages"]) if idx not in to_delete]
                    new_start = max(0, min(len(remaining), old_start - removed_before))
                    self.history.update(sessionId="", messages=remaining, contextStartIndex=new_start)
                    self.save("history.json", self.history)
                    self.chat_queue.submit(self.backend.close)
                self.state()
            elif op == "clearHistory":
                if self.active:
                    raise RuntimeError("等艾莲回复完再管理聊天记录。")
                self.history.update(sessionId="", messages=[], contextStartIndex=0)
                self.save("history.json", self.history)
                self.chat_queue.submit(self.backend.close)
                self.state()
            elif op == "size":
                self.ui.update(width=request["width"], height=request["height"])
                self.save("chat-ui.json", self.ui)
            elif op == "recognize":
                cancelled = self.recordings[request["id"]] = threading.Event()
                self.stt_queue.submit(self.recognize, request, cancelled)
            elif op == "cancelRecognition":
                if cancelled := self.recordings.get(request["id"]):
                    cancelled.set()

    def close(self):
        if self.latest:
            self.latest.mute.set()
        if self.active:
            self.active.cancelled.set()
        for cancelled in list(self.recordings.values()):
            cancelled.set()
        self.chat_queue.shutdown(wait=False, cancel_futures=True)
        self.speech_queue.shutdown(wait=False, cancel_futures=True)
        self.stt_queue.shutdown(wait=False, cancel_futures=True)
        self.backend.close()
        self.tts.close()
        self.stt.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--assets", type=Path, required=True)
    args = parser.parse_args()
    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8")
    bridge = Bridge(args.native, args.assets)
    try:
        for line in sys.stdin:
            request = {}
            try:
                request = json.loads(line)
                bridge.dispatch(request)
            except Exception as exc:
                bridge.emit("error", id=request.get("id", 0), message=str(exc))
    finally:
        bridge.close()


if __name__ == "__main__":
    main()

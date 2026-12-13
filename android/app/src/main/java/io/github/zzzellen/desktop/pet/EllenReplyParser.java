package io.github.zzzellen.desktop.pet;

import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Direct Android port of Windows Ellen reply tag parser, inline action/memory extractor,
 * speech cleaner, and streaming sentence splitter (tools/agent_bridge.py).
 */
final class EllenReplyParser {
    private static final Pattern MEMORY_TAG = Pattern.compile(
            "[\\[【]\\s*(?:mem|memory|记忆|记住)\\s*[:：]\\s*([^\\]】\\r\\n]+)[\\]】]", Pattern.CASE_INSENSITIVE);
    private static final Pattern FORGET_TAG = Pattern.compile(
            "[\\[【]\\s*(?:forget|delmem|del_mem|忘记|忘掉|删除记忆)\\s*[:：]\\s*([^\\]】\\r\\n]+)[\\]】]", Pattern.CASE_INSENSITIVE);
    private static final Pattern BARE_MOTION = Pattern.compile(
            "^\\s*\\[(?:auto|campus|relaxed|thinking|curious)\\](?!\\()", Pattern.CASE_INSENSITIVE);
    private static final Pattern ACTION_TAG = Pattern.compile(
            "[\\[【]\\s*(?:act|action|动作)\\s*[:：]\\s*([^\\]】\\r\\n]+)[\\]】]", Pattern.CASE_INSENSITIVE);

    private static final Map<String, String> EMOTION_ALIASES = new HashMap<>();
    private static final Pattern EMOTION_TAG;

    private static final Pattern MEMORY_STANDALONE;
    private static final Pattern MEMORY_INLINE;
    private static final Pattern FORGET_STANDALONE;
    private static final Pattern FORGET_INLINE;
    private static final Pattern ACTION_STANDALONE;
    private static final Pattern ACTION_INLINE;
    private static final Pattern EMOTION_STANDALONE;
    private static final Pattern EMOTION_INLINE;

    private static final Pattern SOURCE_MARKER = Pattern.compile("\\[来源\\]|【来源】|(?:^|\\n)来源[:：]", Pattern.MULTILINE);
    private static final Pattern THINK_BLOCK = Pattern.compile("<think>[\\s\\S]*?</think>", Pattern.CASE_INSENSITIVE);
    private static final Pattern THINK_UNCLOSED = Pattern.compile("<think>[\\s\\S]*$", Pattern.CASE_INSENSITIVE);
    private static final Pattern CITATION_MARK = Pattern.compile("\\ue200[^\\ue201]*\\ue201");
    private static final Pattern SENTENCE_SPLIT = Pattern.compile("[。！？!?；;\\n]+|\\.(?=\\s|$)|…{2,}");
    private static final Pattern FENCED_CODE = Pattern.compile("```[\\s\\S]*?```|```[\\s\\S]*$");
    private static final Pattern INLINE_CODE = Pattern.compile("`([^`\\n]+)`");
    private static final Pattern MD_LINK = Pattern.compile("\\[([^\\]]+)\\]\\((?:https?://|file://)[^)]+\\)");
    private static final Pattern UNCLOSED_MD_LINK = Pattern.compile("\\[[^\\]]*(?:\\]\\([^)]*)?$");
    private static final Pattern RAW_URL = Pattern.compile("(?:https?://|file://)[^\\s）)\\]>]+");
    private static final Pattern MD_DECOR = Pattern.compile("(?:^|\\n)\\s{0,3}(?:#{1,6}\\s+|[-*+]\\s+|\\d+\\.\\s+|>\\s*)");
    private static final Pattern MD_EMPH = Pattern.compile("(\\*\\*|__|\\*|~~)");

    private static final Map<String, String> ACTION_OUTFIT_MAP = new HashMap<>();
    private static final Map<String, String> ACTION_MOTION_MAP = new HashMap<>();

    static {
        String[][] emoPairs = {
                {"calm", "calm"}, {"normal", "calm"}, {"neutral", "calm"}, {"平静", "calm"}, {"日常", "calm"},
                {"lazy", "lazy"}, {"sleepy", "lazy"}, {"tired", "lazy"}, {"慵懒", "lazy"}, {"犯困", "lazy"},
                {"happy", "happy"}, {"joy", "happy"}, {"sweet", "happy"}, {"开心", "happy"}, {"愉快", "happy"},
                {"tsundere", "tsundere"}, {"annoyed", "tsundere"}, {"complain", "tsundere"},
                {"傲娇", "tsundere"}, {"吐槽", "tsundere"}, {"嫌麻烦", "tsundere"},
                {"serious", "serious"}, {"work", "serious"}, {"reliable", "serious"}, {"认真", "serious"}, {"严肃", "serious"},
        };
        for (String[] p : emoPairs) {
            EMOTION_ALIASES.put(p[0], p[1]);
        }
        List<String> keys = new ArrayList<>(EMOTION_ALIASES.keySet());
        keys.sort(Comparator.comparingInt(String::length).reversed());
        StringBuilder names = new StringBuilder();
        for (int i = 0; i < keys.size(); i++) {
            if (i > 0) names.append('|');
            names.append(Pattern.quote(keys.get(i)));
        }
        EMOTION_TAG = Pattern.compile("\\[[ \\t]*(" + names + ")[ \\t]*\\](?!\\()", Pattern.CASE_INSENSITIVE);

        MEMORY_STANDALONE = standalonePattern(MEMORY_TAG);
        MEMORY_INLINE = inlinePattern(MEMORY_TAG);
        FORGET_STANDALONE = standalonePattern(FORGET_TAG);
        FORGET_INLINE = inlinePattern(FORGET_TAG);
        ACTION_STANDALONE = standalonePattern(ACTION_TAG);
        ACTION_INLINE = inlinePattern(ACTION_TAG);
        EMOTION_STANDALONE = standalonePattern(EMOTION_TAG);
        EMOTION_INLINE = inlinePattern(EMOTION_TAG);

        String[][] outfits = {
                {"school", "school"}, {"校服", "school"}, {"制服", "school"}, {"学生装", "school"},
                {"maid", "maid"}, {"女仆", "maid"}, {"女仆装", "maid"}, {"家政服", "maid"},
        };
        for (String[] p : outfits) ACTION_OUTFIT_MAP.put(p[0], p[1]);

        String[][] motions = {
                {"auto", "auto"}, {"自动", "auto"}, {"自动轮播", "auto"}, {"轮播", "auto"},
                {"seated", "seated"}, {"sit", "seated"}, {"rest", "seated"}, {"坐", "seated"},
                {"坐下", "seated"}, {"坐下休息", "seated"}, {"休息", "seated"},
                {"stand", "stand"}, {"standing", "stand"}, {"站", "stand"}, {"站起", "stand"},
                {"站起来", "stand"}, {"起身", "stand"},
                {"campus", "campus"}, {"城市站立", "campus"}, {"常规站立", "campus"}, {"站立", "campus"},
                {"relaxed", "relaxed"}, {"抱臂", "relaxed"}, {"抱臂放松", "relaxed"}, {"放松", "relaxed"},
                {"thinking", "thinking"}, {"托腮", "thinking"}, {"托腮思考", "thinking"}, {"思考", "thinking"},
                {"curious", "curious"}, {"抬手", "curious"}, {"抬手轻动", "curious"}, {"挥手", "curious"}, {"好奇", "curious"},
        };
        for (String[] p : motions) ACTION_MOTION_MAP.put(p[0], p[1]);
    }

    private static Pattern standalonePattern(Pattern tag) {
        String expr = tag.pattern();
        return Pattern.compile("^[ \\t]*(?:" + expr + ")(?:[ \\t]*(?:" + expr + "))*[ \\t]*(?:\\r?\\n|$)",
                tag.flags() | Pattern.MULTILINE);
    }

    private static Pattern inlinePattern(Pattern tag) {
        String expr = tag.pattern();
        return Pattern.compile("[ \\t]*(?:" + expr + ")(?:[ \\t]*(?:" + expr + "))*[ \\t]*", tag.flags());
    }

    private static String stripTags(String text, Pattern standalone, Pattern inline) {
        String s = standalone.matcher(text).replaceAll("");
        return inline.matcher(s).replaceAll("");
    }

    static final class ParsedReply {
        final String emotion;
        final String visibleText;

        ParsedReply(String emotion, String visibleText) {
            this.emotion = emotion;
            this.visibleText = visibleText;
        }
    }

    static final class PetAction {
        final String type;  // "outfit" | "motion"
        final String value;

        PetAction(String type, String value) {
            this.type = type;
            this.value = value;
        }

        @Override
        public String toString() {
            return type + "=" + value;
        }
    }

    static final class MemoryPair {
        final String key;
        final String value;

        MemoryPair(String key, String value) {
            this.key = key;
            this.value = value;
        }
    }

    static final class SpokenChunk {
        final String text;
        final String emotion;

        SpokenChunk(String text, String emotion) {
            this.text = text;
            this.emotion = emotion;
        }
    }

    static ParsedReply stripReplyTags(String raw, boolean finished) {
        String visible = raw == null ? "" : raw;
        visible = THINK_BLOCK.matcher(visible).replaceAll("");
        visible = THINK_UNCLOSED.matcher(visible).replaceAll("");
        visible = CITATION_MARK.matcher(visible).replaceAll("");
        int citeIdx = visible.indexOf('\ue200');
        if (citeIdx >= 0) {
            visible = visible.substring(0, citeIdx);
        }
        visible = stripTags(visible, MEMORY_STANDALONE, MEMORY_INLINE);
        visible = stripTags(visible, FORGET_STANDALONE, FORGET_INLINE);
        visible = stripTags(visible, ACTION_STANDALONE, ACTION_INLINE);
        if (!finished) {
            int lastOpen = Math.max(visible.lastIndexOf('['), visible.lastIndexOf('【'));
            int lastClose = Math.max(visible.lastIndexOf(']'), visible.lastIndexOf('】'));
            if (lastOpen > lastClose
                    && visible.indexOf('\n', lastOpen) < 0
                    && visible.indexOf('\r', lastOpen) < 0) {
                visible = visible.substring(0, lastOpen);
            }
        }
        Matcher m = EMOTION_TAG.matcher(visible);
        String emotion = "calm";
        if (m.find()) {
            String key = m.group(1).toLowerCase(Locale.ROOT);
            String mapped = EMOTION_ALIASES.get(key);
            if (mapped != null) {
                emotion = mapped;
            }
        }
        visible = stripTags(visible, EMOTION_STANDALONE, EMOTION_INLINE);
        return new ParsedReply(emotion, BARE_MOTION.matcher(visible).replaceFirst("").trim());
    }

    static List<PetAction> parseInlineActions(String raw) {
        List<PetAction> found = new ArrayList<>();
        if (raw == null || raw.isEmpty()) {
            return found;
        }
        Set<String> seen = new HashSet<>();
        Matcher m = ACTION_TAG.matcher(raw);
        while (m.find()) {
            String body = m.group(1);
            for (String part : body.split("[,，;；]+")) {
                String token = part.trim();
                if (token.isEmpty()) continue;
                String type = null;
                String val = null;
                if (token.contains("=") || token.contains(":") || token.contains("：")) {
                    String[] kv = token.split("[=:：]", 2);
                    String k = kv[0].trim().toLowerCase(Locale.ROOT);
                    String v = kv.length > 1 ? kv[1].trim().toLowerCase(Locale.ROOT) : "";
                    if ((k.equals("outfit") || k.equals("服装") || k.equals("换装") || k.equals("衣服"))
                            && ACTION_OUTFIT_MAP.containsKey(v)) {
                        type = "outfit";
                        val = ACTION_OUTFIT_MAP.get(v);
                    } else if ((k.equals("motion") || k.equals("pose") || k.equals("动作") || k.equals("姿势"))
                            && ACTION_MOTION_MAP.containsKey(v)) {
                        type = "motion";
                        val = ACTION_MOTION_MAP.get(v);
                    }
                } else {
                    String v = token.toLowerCase(Locale.ROOT);
                    if (ACTION_OUTFIT_MAP.containsKey(v)) {
                        type = "outfit";
                        val = ACTION_OUTFIT_MAP.get(v);
                    } else if (ACTION_MOTION_MAP.containsKey(v)) {
                        type = "motion";
                        val = ACTION_MOTION_MAP.get(v);
                    }
                }
                if (type != null && val != null && seen.add(type + "=" + val)) {
                    found.add(new PetAction(type, val));
                }
            }
        }
        return found;
    }

    static List<MemoryPair> parseInlineMemories(String userText, String raw) {
        if (!hasMemoryWriteIntent(userText)) return Collections.emptyList();
        List<MemoryPair> found = new ArrayList<>();
        if (raw == null || raw.isEmpty()) {
            return found;
        }
        Matcher m = MEMORY_TAG.matcher(raw);
        while (m.find()) {
            String body = m.group(1).trim();
            if (body.isEmpty()) continue;
            String[] kv = body.split("[:：=]", 2);
            if (kv.length == 2 && !kv[0].trim().isEmpty() && !kv[1].trim().isEmpty()) {
                found.add(new MemoryPair(kv[0].trim(), kv[1].trim()));
            } else {
                found.add(new MemoryPair("偏好", body));
            }
        }
        return found;
    }

    static List<String> parseInlineForgets(String userText, String raw) {
        if (!hasMemoryForgetIntent(userText)) return Collections.emptyList();
        List<String> found = new ArrayList<>();
        if (raw == null || raw.isEmpty()) {
            return found;
        }
        Matcher m = FORGET_TAG.matcher(raw);
        while (m.find()) {
            String key = m.group(1).trim();
            if (!key.isEmpty()) {
                found.add(key);
            }
        }
        return found;
    }

    static boolean hasMemoryWriteIntent(String raw) {
        if (raw == null) return false;
        String low = raw.trim().toLowerCase(Locale.ROOT);
        if (low.isEmpty()) return false;
        if (hasMemoryForgetIntent(low)) return false;
        if (low.contains("不要记住") || low.contains("别记住") || low.contains("don't remember")
                || low.contains("do not remember") || low.contains("do you remember")
                || low.contains("还记得")) return false;
        String[] triggers = {
                "记住", "帮我记", "记一下", "记下来", "记着", "别忘了", "不要忘了", "别忘记",
                "以后叫我", "叫我", "我叫", "我的名字", "我喜欢", "我爱喝", "我爱吃",
                "我讨厌", "我不喜欢", "我不吃", "我不喝", "我过敏", "我习惯", "我每天",
                "我住在", "我生日", "我的生日", "我的工作", "我在做",
                "remember", "don't forget", "do not forget", "不要忘记", "my name is", "call me", "i like ", "i prefer ",
        };
        for (String t : triggers) {
            if (low.contains(t)) return true;
        }
        return false;
    }

    static boolean hasMemoryForgetIntent(String raw) {
        if (raw == null) return false;
        String low = raw.trim().toLowerCase(Locale.ROOT);
        if (low.isEmpty()) return false;
        low = low.replace("别忘记", "").replace("不要忘记", "").replace("don't forget", "")
                .replace("do not forget", "");
        String[] triggers = {
                "忘掉", "忘记", "删掉记忆", "删除记忆", "忘了吧", "别再记", "不要再记", "forget",
        };
        for (String t : triggers) {
            if (low.contains(t)) return true;
        }
        return false;
    }

    static String cleanForSpeech(String text) {
        if (text == null || text.isEmpty()) {
            return "";
        }
        String body = SOURCE_MARKER.split(text, 2)[0].trim();
        body = FENCED_CODE.matcher(body).replaceAll(" ");
        body = MD_LINK.matcher(body).replaceAll("$1");
        body = RAW_URL.matcher(body).replaceAll("");
        body = INLINE_CODE.matcher(body).replaceAll("$1");
        body = MD_DECOR.matcher(body).replaceAll("\n");
        body = MD_EMPH.matcher(body).replaceAll("");
        body = body.replaceAll("[ \\t]+", " ");
        body = body.replaceAll("\\n{2,}", "\n").trim();
        return body;
    }

    static String emotionLabelZh(String emotion) {
        if (emotion == null) return "平静";
        return switch (emotion.toLowerCase(Locale.ROOT)) {
            case "lazy" -> "慵懒";
            case "happy" -> "开心";
            case "tsundere" -> "傲娇";
            case "serious" -> "认真";
            default -> "平静";
        };
    }

    static boolean wantsScreenCapture(String raw) {
        if (raw == null) return false;
        String low = raw.trim().toLowerCase(Locale.ROOT);
        if (low.isEmpty()) return false;
        String[] negatives = {"别截屏", "不要截屏", "不用截屏", "别截图", "别看屏幕", "不要看屏幕", "不用看屏幕", "don't screenshot"};
        for (String neg : negatives) {
            if (low.contains(neg)) return false;
        }
        String[] triggers = {
                "截屏", "截图", "看屏幕", "看看屏幕", "看下屏幕", "看一下屏幕", "看我屏幕",
                "看看当前画面", "看下当前画面", "当前画面", "当前界面", "屏幕上", "画面里",
                "帮我看下这个", "帮我看看这个", "看下这个页面", "看看这个页面", "看看手机",
                "看下报错", "看看报错", "看看我的屏", "看下我的屏",
                "screenshot", "capture screen", "see my screen", "look at the screen", "look at my screen",
        };
        for (String t : triggers) {
            if (low.contains(t)) return true;
        }
        return false;
    }

    static PetAction matchFastVoiceCommand(String raw) {
        if (raw == null) return null;
        String norm = raw.replaceAll("[\\s.,!?~。，！？、～…]+", "");
        if (norm.isEmpty()) return null;
        return switch (norm) {
            case "抱臂", "抱臂放松", "放松一下" -> new PetAction("motion", "relaxed");
            case "托腮", "托腮思考", "思考一下" -> new PetAction("motion", "thinking");
            case "抬手", "抬手轻动", "打个招呼", "挥手" -> new PetAction("motion", "curious");
            case "站好", "城市站立", "常规站立" -> new PetAction("motion", "campus");
            case "恢复自动", "自动轮播" -> new PetAction("motion", "auto");
            default -> null;
        };
    }

    /**
     * Streaming sentence splitter ported from Windows SpeechFormatter (tools/agent_bridge.py).
     */
    static final class SpeechFormatter {
        private final int maxSpokenChars;
        private int spokenOffset;
        private int emittedChars;
        private String emotion = "calm";

        SpeechFormatter() {
            this(260);
        }

        SpeechFormatter(int maxSpokenChars) {
            this.maxSpokenChars = maxSpokenChars;
        }

        static final class FeedResult {
            final String emotion;
            final String visibleText;
            final List<SpokenChunk> chunks;

            FeedResult(String emotion, String visibleText, List<SpokenChunk> chunks) {
                this.emotion = emotion;
                this.visibleText = visibleText;
                this.chunks = chunks;
            }
        }

        FeedResult feed(String raw, boolean finished) {
            ParsedReply parsed = stripReplyTags(raw, finished);
            this.emotion = parsed.emotion;
            List<SpokenChunk> chunks = new ArrayList<>();

            if (!finished && countOccurrences(raw, "```") % 2 == 1) {
                return new FeedResult(parsed.emotion, parsed.visibleText, chunks);
            }

            String streamSource = parsed.visibleText;
            if (!finished) {
                streamSource = UNCLOSED_MD_LINK.matcher(streamSource).replaceAll("");
            }

            String spokenBody = cleanForSpeech(streamSource);
            if (emittedChars >= maxSpokenChars) {
                return new FeedResult(parsed.emotion, parsed.visibleText, chunks);
            }

            if (spokenOffset > spokenBody.length()) {
                spokenOffset = spokenBody.length();
            }

            Matcher matcher = SENTENCE_SPLIT.matcher(spokenBody);
            while (matcher.find(spokenOffset)) {
                // A trailing period after a digit may be the start of a decimal in the next delta.
                if (!finished && matcher.end() == spokenBody.length() && matcher.group().equals(".")
                        && matcher.start() > 0 && Character.isDigit(spokenBody.charAt(matcher.start() - 1))) {
                    break;
                }
                String piece = spokenBody.substring(spokenOffset, matcher.end()).trim();
                spokenOffset = matcher.end();
                if (!hasSpokenContent(piece)) {
                    continue;
                }
                if (emittedChars + piece.length() > maxSpokenChars && emittedChars > 0) {
                    emittedChars = maxSpokenChars;
                    break;
                }
                chunks.add(new SpokenChunk(piece, this.emotion));
                emittedChars += piece.length();
                if (emittedChars >= maxSpokenChars) {
                    break;
                }
            }

            if (finished && emittedChars < maxSpokenChars && spokenOffset < spokenBody.length()) {
                String tail = spokenBody.substring(spokenOffset).trim();
                if (hasSpokenContent(tail)) {
                    int remaining = maxSpokenChars - emittedChars;
                    if (tail.length() > remaining && remaining > 20) {
                        tail = tail.substring(0, remaining).replaceAll("[，,、 ]+$", "") + "。";
                    }
                    chunks.add(new SpokenChunk(tail, this.emotion));
                    emittedChars += tail.length();
                    spokenOffset = spokenBody.length();
                }
            }

            return new FeedResult(parsed.emotion, parsed.visibleText, chunks);
        }

        private static boolean hasSpokenContent(String s) {
            return !s.replaceAll("[。！？!?；;.…\\s,，]+", "").isEmpty();
        }

        private static int countOccurrences(String s, String sub) {
            if (s == null || s.isEmpty()) return 0;
            int count = 0;
            int idx = 0;
            while ((idx = s.indexOf(sub, idx)) >= 0) {
                count++;
                idx += sub.length();
            }
            return count;
        }
    }
}

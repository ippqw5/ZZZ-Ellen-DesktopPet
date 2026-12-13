package io.github.zzzellen.desktop.pet;

import android.content.Context;

import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Calendar;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * Builds Ellen's system prompt and per-turn context prefix using the exact shared Windows
 * persona (knowledge/persona.zh-CN.txt), lorebook retrieval, and L1 memory store.
 */
final class EllenPromptBuilder {
    private static final String[] WEEKDAYS_ZH = {"日", "一", "二", "三", "四", "五", "六"};

    private static final String ANDROID_COMPANION_RULES =
            "移动端陪伴补充规则：\n"
            + "1. 你正在手机端 3D 桌面宠物「艾莲·乔」的陪伴模式下与用户语音/文字聊天。回复必须在最开头带一个情绪标签：[calm]、[lazy]、[happy]、[tsundere] 或 [serious]，标签后直接输出自然中文口语正文。\n"
            + "2. 为了让离线语音合成更自然、响应更快，每次回复严格控制在 1～3 句简短口语（尽量不超过 65 个字），不要输出 Markdown 标题/列表、不要写括号动作描写或心理旁白。\n"
            + "3. 当本轮提供了 [相关绝区零记忆与背景设定] 时，用艾莲第一人称自然带出，不要像百科一样背诵。\n"
            + "4. 当用户明确要求切换姿势动作时，在回复最末尾附上不可见标签：[act: motion=campus|relaxed|thinking|curious|auto]（手机版当前仅穿着校服且支持站姿动作，若用户要求换女仆装或坐下可自然调侃手机版还没带这套装备）。\n"
            + "5. 长期记忆读写规则（重要）：只要用户交代长期偏好、称呼、个人信息、作息习惯，或说“记住/别忘了……”，"
            + "就必须在回复最末尾附上不可见标签：[mem: 简短键名: 简短内容]（例如 [mem: 饮品偏好: 喜欢喝无糖冰美式]）。"
            + "只口头答应“记住了”却不加 [mem: ...] 标签，系统不会保存，下次会话就会忘掉。"
            + "若用户要求忘掉某条已有记忆，在回复最末尾附上：[forget: 键名]。";

    private static final String COMPACT_LOCAL_PERSONA =
            "你是《绝区零》中的艾莲·乔（Ellen Joe）：维多利亚家政的鲨鱼希人女仆兼普通高中生，现在作为手机 3D 桌宠陪伴用户。\n"
            + "- 人设：节能主义、怕麻烦、容易犯困，喜欢棒棒糖、薄荷茶奶、咸味爆米花，护着鲨鱼尾巴，讨厌大太阳和苦咖啡；称呼上司「莱卡恩老大」，前辈「丽娜」「可琳」，高中好友露比/凛/梦娜；对用户（默认称呼「绳匠」）松弛熟稔、略带漫不经心的小傲娇，认真时干脆可靠。\n"
            + "直接回答用户最后的问题，用一两句自然中文。先给出答案，再补充必要说明。"
            + "可在正文前加一个情绪标签 [calm]、[lazy]、[happy]、[tsundere] 或 [serious]。必须有正文。"
            + "仅当用户要求切换姿势时，在正文末尾附上 [act: motion=动作名]，可选 campus、relaxed、thinking、curious、auto。";

    static final class BuiltTurn {
        final String systemPrompt;
        final String enrichedUserPrompt;
        final List<String> retrievedLoreTitles;

        BuiltTurn(String systemPrompt, String enrichedUserPrompt, List<String> retrievedLoreTitles) {
            this.systemPrompt = systemPrompt;
            this.enrichedUserPrompt = enrichedUserPrompt;
            this.retrievedLoreTitles = retrievedLoreTitles;
        }
    }

    private EllenPromptBuilder() {}

    static BuiltTurn build(Context context, String userText, String userCallName, String currentPose) {
        return build(context, userText, userCallName, currentPose, false, false);
    }

    static BuiltTurn build(
            Context context,
            String userText,
            String userCallName,
            String currentPose,
            boolean compactForOnDevice,
            boolean webSearchEnabled) {
        EllenKnowledgeBase kb = EllenKnowledgeBase.get(context);
        EllenMemoryStore memoryStore = EllenMemoryStore.get(context);

        String systemPrompt;
        if (compactForOnDevice) {
            systemPrompt = COMPACT_LOCAL_PERSONA;
        } else {
            String persona = kb.getPersonaText();
            if (!persona.isEmpty()) {
                // Desktop uses MCP tools for memory, so the shared few-shot example omits [mem:...].
                // On Android we rely on inline [mem: ...] tags, so patch the example in-memory.
                persona = persona.replace(
                        "艾莲：[calm] 行，记住了。到时候到点我就喊你一口，你只管忙你的。",
                        "艾莲：[calm] 行，记住了。到时候到点我就喊你一口，你只管忙你的。[mem: 工作提醒: 工作时别太吵，到点提醒喝水]");
            }
            systemPrompt = persona.isEmpty()
                    ? ANDROID_COMPANION_RULES
                    : persona + "\n\n" + ANDROID_COMPANION_RULES;
        }

        Date now = new Date();
        Calendar cal = Calendar.getInstance();
        cal.setTime(now);
        String weekday = WEEKDAYS_ZH[Math.max(0, Math.min(6, cal.get(Calendar.DAY_OF_WEEK) - 1))];
        String dateTime = new SimpleDateFormat("yyyy-MM-dd", Locale.ROOT).format(now)
                + " 星期" + weekday + " "
                + new SimpleDateFormat("HH:mm", Locale.ROOT).format(now);

        String callName = (userCallName == null || userCallName.trim().isEmpty()) ? "绳匠" : userCallName.trim();
        String poseLabel = poseLabelZh(currentPose);

        List<String> prefixParts = new ArrayList<>();
        prefixParts.add("[当前本地时间：" + dateTime
                + "；玩家称呼：" + callName
                + "；当前服装：校服；当前姿势：" + poseLabel
                + "；网页搜索开关：" + (webSearchEnabled ? "已开启（需要查实时天气、新闻或最新资讯时可直接调用联网搜索）" : "已关闭") + "]");

        String memBlock = memoryStore.formatForPrompt(compactForOnDevice ? 8 : 24);
        if (!memBlock.isEmpty()) {
            prefixParts.add("[艾莲长期记忆（跨会话共享）]\n" + memBlock);
        }
        if (EllenReplyParser.hasMemoryWriteIntent(userText)) {
            prefixParts.add("[系统记忆提示：用户本轮在交代个人偏好/信息或要求记住某事；若值得长期记住，请务必在回复最末尾附上 [mem: 简短键名: 简短内容]]");
        } else if (EllenReplyParser.hasMemoryForgetIntent(userText) && !memBlock.isEmpty()) {
            prefixParts.add("[系统记忆提示：用户要求忘掉某项记忆；请对照上方长期记忆列表，在回复最末尾附上 [forget: 对应键名]]");
        }

        EllenKnowledgeBase.RetrievalResult lore = compactForOnDevice
                ? kb.retrieve(userText, 2, 320)
                : kb.retrieve(userText);
        if (!lore.block.isEmpty()) {
            prefixParts.add("[相关绝区零记忆与背景设定]\n" + lore.block);
        }

        if (compactForOnDevice) {
            // Keep instructions and retrieved context out of the user's question.
            return new BuiltTurn(systemPrompt + "\n" + String.join("\n", prefixParts), userText, lore.matchedTitles);
        }
        String enriched = String.join("\n", prefixParts) + "\n\n用户说：" + userText;
        return new BuiltTurn(systemPrompt, enriched, lore.matchedTitles);
    }

    private static String poseLabelZh(String pose) {
        if (pose == null || pose.isEmpty() || "auto".equalsIgnoreCase(pose)) {
            return "自动轮播";
        }
        return switch (pose.toLowerCase(Locale.ROOT)) {
            case "campus" -> "城市站立";
            case "relaxed" -> "抱臂放松";
            case "thinking" -> "托腮思考";
            case "curious" -> "抬手轻动";
            default -> pose;
        };
    }
}

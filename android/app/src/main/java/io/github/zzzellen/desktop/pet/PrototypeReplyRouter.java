package io.github.zzzellen.desktop.pet;

/**
 * Lightweight local rule-based reply router for testing offline STT -> Ellen TTS
 * without requiring an LLM backend yet.
 */
final class PrototypeReplyRouter {
    static final class Reply {
        final String text;
        final String emotion;

        Reply(String text, String emotion) {
            this.text = text;
            this.emotion = emotion;
        }
    }

    private PrototypeReplyRouter() {}

    static Reply route(String transcript, boolean echoMode, String selectedEmotion) {
        String heard = transcript == null ? "" : transcript.trim();
        if (heard.isEmpty()) {
            return new Reply("嗯？没听清，再说一遍。", "lazy");
        }
        if (echoMode) {
            return new Reply(heard, selectedEmotion != null ? selectedEmotion : "calm");
        }

        if (containsAny(heard, "困", "睡", "累", "休息", "哈欠", "摸鱼", "歇")) {
            return new Reply("好困啊，今天的工作能不能先放一放，我想歇会儿。", "lazy");
        }
        if (containsAny(heard, "棒棒糖", "糖", "甜", "冰淇淋", "好吃", "开心", "赢", "奶茶")) {
            return new Reply("诶，居然还有棒棒糖？算你有眼光，这次就原谅你啦。", "happy");
        }
        if (containsAny(heard, "傲娇", "笨蛋", "哼", "等我", "喜欢", "可爱", "鲨鱼")) {
            return new Reply("哼，才不是特意等你的，只是顺路而已，别想太多。", "tsundere");
        }
        if (containsAny(heard, "委托", "任务", "战斗", "工作", "帮忙", "绳匠", "清除")) {
            return new Reply("收到委托了，跟我来，前面的麻烦交给我处理。", "serious");
        }
        if (containsAny(heard, "你好", "早安", "早上好", "晚上好", "在吗", "艾莲", "哈喽")) {
            return new Reply("嗯，听到了，有什么事快说，我等会儿还要补个觉。", "calm");
        }
        return new Reply("嗯，你刚说的是，" + heard + "。我知道了。", selectedEmotion != null ? selectedEmotion : "calm");
    }

    private static boolean containsAny(String text, String... keywords) {
        for (String kw : keywords) {
            if (text.contains(kw)) {
                return true;
            }
        }
        return false;
    }
}

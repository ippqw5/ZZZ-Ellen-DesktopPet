package io.github.zzzellen.desktop.pet;

/** Run with java -ea after compiling alongside EllenReplyParser.java. */
public final class EllenReplyParserTest {
    public static void main(String[] args) {
        if (!EllenReplyParserTest.class.desiredAssertionStatus()) throw new AssertionError("Use -ea");
        String question = "What is two plus three?";
        String tags = "[tsundere] [thinking] [mem: 饮品偏好: 爱喝乌龙茶]";
        assert EllenReplyParser.stripReplyTags(tags, true).visibleText.isEmpty();
        assert EllenReplyParser.stripReplyTags("[auto] 五。", true).visibleText.equals("五。");
        assert EllenReplyParser.stripReplyTags("[thinking](https://example.com)", true)
                .visibleText.startsWith("[thinking](");
        assert EllenReplyParser.parseInlineMemories(question, tags).isEmpty();
        assert EllenReplyParser.parseInlineMemories(question, "五。[mem: 记忆: 昨天学过算术题]").isEmpty();
        assert EllenReplyParser.parseInlineMemories("不要记住我的名字", tags).isEmpty();
        assert EllenReplyParser.parseInlineMemories("你还记得我喜欢喝什么吗？", tags).isEmpty();
        String reply = "好的。[mem: 饮品偏好: 爱喝乌龙茶]";
        assert EllenReplyParser.parseInlineMemories("我喜欢喝乌龙茶", reply).get(0).value.equals("爱喝乌龙茶");
        assert EllenReplyParser.parseInlineMemories("别忘记我爱喝乌龙茶", reply).size() == 1;
        String forget = "好。[forget: 饮品偏好]";
        assert EllenReplyParser.parseInlineForgets(question, forget).isEmpty();
        assert EllenReplyParser.parseInlineForgets("别忘记我爱喝乌龙茶", forget).isEmpty();
        assert EllenReplyParser.parseInlineForgets("Don't forget my tea", forget).isEmpty();
        assert EllenReplyParser.parseInlineForgets("忘掉饮品偏好", forget).get(0).equals("饮品偏好");
    }
}

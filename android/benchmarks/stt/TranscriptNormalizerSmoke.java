package io.github.zzzellen.desktop.pet;

import java.io.BufferedReader;
import java.io.StringReader;
import java.util.Map;

public final class TranscriptNormalizerSmoke {
    public static void main(String[] args) throws Exception {
        expect("仓库的货物靠升降机搬运", "仓库的货物靠升降机搬运", Map.of());
        expect("请找一下爱莲说的原文", "请找一下爱莲说的原文", Map.of());
        expect("升降，旋转和搬运", "升降，旋转和搬运", Map.of());
        expect("升降帮忙引导一条最近的道路", "绳匠帮忙引导一条最近的道路", Map.of());
        expect("爱莲，帮我看一眼屏幕", "艾莲，帮我看一眼屏幕", Map.of());
        expect("爱莲。", "艾莲。", Map.of());
        expect("ALEN在 GitHub 上搜一下", "ALEN在 GitHub 上搜一下", Map.of());
        expect("AL 合金", "AL 合金", Map.of());
        expect("ALEN 帮我查一下怪物猎人灵月 D L C", "Ellen 帮我查一下怪物猎人灵月 DLC", Map.of());
        expect("这个 D. L. C. 什么时候出", "这个 DLC. 什么时候出", Map.of());
        expect("这个 D C 什么时候出", "这个 D C 什么时候出", Map.of());
        expect("SuperDLC", "SuperDLC", Map.of());
        expect("查下圆沙沙和绝区灵", "查下圆鲨鲨和绝区零", Map.of());

        Map<String, String> alias;
        try (var reader = new BufferedReader(new StringReader("\uFEFF怪物猎人灵月\t怪物猎人凌越\n"
                + "# Notes\tdo not apply\n" + "\t空键\n" + "空值\t\n" + "无分隔符\n"))) {
            alias = TranscriptNormalizer.readAliases(reader);
        }
        if (!alias.equals(Map.of("怪物猎人灵月", "怪物猎人凌越"))) {
            throw new AssertionError("Unexpected aliases: " + alias);
        }
        expect("A帮我查一下怪物猎人灵月 D L C", "A帮我查一下怪物猎人凌越 DLC", alias);
        expect("AL帮我查一下怪物猎人灵月 D L C", "Ellen帮我查一下怪物猎人凌越 DLC", alias);
        expect("灵月今天来开会", "灵月今天来开会", alias);
        System.out.println("Transcript normalization smoke tests passed.");
    }

    private static void expect(String heard, String expected, Map<String, String> aliases) {
        String actual = TranscriptNormalizer.normalize(heard, aliases);
        if (!expected.equals(actual)) {
            throw new AssertionError("Expected " + expected + " but got " + actual);
        }
    }
}

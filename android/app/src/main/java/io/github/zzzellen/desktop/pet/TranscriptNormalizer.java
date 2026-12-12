package io.github.zzzellen.desktop.pet;

import java.io.BufferedReader;
import java.io.IOException;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.regex.Pattern;

final class TranscriptNormalizer {
    private static final String ADDRESS_SEPARATOR = "[\\s，,、：:]*";
    private static final String REQUEST = "(?:帮我|帮忙|请|看看|看一下|能不能|可以帮)";
    private static final Pattern ELLEN_ZH = Pattern.compile(
            "^(?:爱莲|艾连)(?=[。！？!?]?$|" + ADDRESS_SEPARATOR + REQUEST + ")");
    private static final Pattern ELLEN_EN = Pattern.compile(
            "(?i)^(?:ellen|elen|alen|ellan|al|el)(?=" + ADDRESS_SEPARATOR + REQUEST + ")");
    private static final Pattern PROXY = Pattern.compile(
            "^(?:升降|圣将)(?=" + ADDRESS_SEPARATOR + REQUEST + ")");
    private static final Pattern DLC = Pattern.compile(
            "(?i)(?<![a-z0-9])d[ .]*l[ .]*c(?![a-z0-9])");

    private TranscriptNormalizer() {}

    static String normalize(String text, Map<String, String> aliases) {
        String normalized = ELLEN_ZH.matcher(text).replaceFirst("艾莲");
        normalized = ELLEN_EN.matcher(normalized).replaceFirst("Ellen");
        normalized = PROXY.matcher(normalized).replaceFirst("绳匠");
        normalized = DLC.matcher(normalized).replaceAll("DLC")
                .replace("圆沙沙", "圆鲨鲨")
                .replace("绝区灵", "绝区零");
        for (Map.Entry<String, String> alias : aliases.entrySet()) {
            normalized = normalized.replace(alias.getKey(), alias.getValue());
        }
        return normalized;
    }

    static Map<String, String> readAliases(BufferedReader reader) throws IOException {
        Map<String, String> aliases = new LinkedHashMap<>();
        String line;
        while ((line = reader.readLine()) != null) {
            if (line.startsWith("\uFEFF")) {
                line = line.substring(1);
            }
            if (line.startsWith("#")) {
                continue;
            }
            String[] pair = line.split("\t", 2);
            if (pair.length == 2 && !pair[0].trim().isEmpty() && !pair[1].trim().isEmpty()) {
                aliases.put(pair[0].trim(), pair[1].trim());
            }
        }
        return aliases;
    }
}

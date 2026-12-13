package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.content.res.AssetManager;
import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Direct Android port of Windows KnowledgeBase (tools/agent_bridge.py), loading the exact
 * shared knowledge/persona.zh-CN.txt and knowledge/*.md lorebook files from assets/knowledge/.
 */
final class EllenKnowledgeBase {
    private static final String TAG = "EllenKnowledgeBase";
    private static final Pattern HEADING = Pattern.compile("^##\\s+(.+?)\\s*$");
    private static final Pattern KW_LINE = Pattern.compile("^(?:关键词|关键字|keywords?)\\s*[:：]\\s*(.+)$", Pattern.CASE_INSENSITIVE);
    private static final Pattern KW_SPLIT = Pattern.compile("[,，、;/|]+");
    private static final Pattern TITLE_SPLIT = Pattern.compile("[、，,/（）()—\\-\\s与和及《》「」]+");

    static final class Card {
        final String title;
        final List<String> keywords;
        final String body;

        Card(String title, List<String> keywords, String body) {
            this.title = title;
            this.keywords = keywords;
            this.body = body;
        }
    }

    static final class RetrievalResult {
        final String block;
        final List<String> matchedTitles;

        RetrievalResult(String block, List<String> matchedTitles) {
            this.block = block;
            this.matchedTitles = matchedTitles;
        }
    }

    private static EllenKnowledgeBase instance;

    static synchronized EllenKnowledgeBase get(Context context) {
        if (instance == null) {
            instance = new EllenKnowledgeBase(context.getApplicationContext());
        }
        return instance;
    }

    private final String personaText;
    private final List<Card> cards;
    private final int fileCount;

    private EllenKnowledgeBase(Context appContext) {
        AssetManager assets = appContext.getAssets();
        this.personaText = readAssetText(assets, "knowledge/persona.zh-CN.txt").trim();

        Map<String, Card> byTitle = new LinkedHashMap<>();
        int loadedFiles = 0;
        try {
            String[] names = assets.list("knowledge");
            if (names != null) {
                Arrays.sort(names);
                for (String name : names) {
                    if (!name.toLowerCase(Locale.ROOT).endsWith(".md")
                            || "readme.md".equalsIgnoreCase(name)) {
                        continue;
                    }
                    String text = readAssetText(assets, "knowledge/" + name);
                    if (!text.isEmpty()) {
                        loadedFiles++;
                        for (Card card : parseMarkdown(text)) {
                            byTitle.put(card.title, card);
                        }
                    }
                }
            }
        } catch (IOException e) {
            Log.w(TAG, "Failed to list knowledge assets", e);
        }
        this.cards = Collections.unmodifiableList(new ArrayList<>(byTitle.values()));
        this.fileCount = loadedFiles;
        Log.i(TAG, "Loaded persona (" + personaText.length() + " chars) and "
                + cards.size() + " lorebook cards from " + fileCount + " files");
    }

    String getPersonaText() {
        return personaText;
    }

    int getCardCount() {
        return cards.size();
    }

    int getFileCount() {
        return fileCount;
    }

    RetrievalResult retrieve(String query) {
        return retrieve(query, 4, 1100);
    }

    RetrievalResult retrieve(String query, int maxCards, int maxChars) {
        if (cards.isEmpty() || query == null || query.trim().isEmpty()) {
            return new RetrievalResult("", Collections.emptyList());
        }
        String qLow = query.toLowerCase(Locale.ROOT);
        final class Scored {
            final int score;
            final int index;
            final Card card;

            Scored(int score, int index, Card card) {
                this.score = score;
                this.index = index;
                this.card = card;
            }
        }
        List<Scored> scored = new ArrayList<>();
        for (int i = 0; i < cards.size(); i++) {
            Card card = cards.get(i);
            int score = 0;
            for (String kw : card.keywords) {
                int weight = Math.max(1, Math.min(kw.length(), 5));
                if (qLow.contains(kw)) {
                    score += 3 * weight;
                }
            }
            if (score > 0) {
                scored.add(new Scored(score, i, card));
            }
        }
        if (scored.isEmpty()) {
            return new RetrievalResult("", Collections.emptyList());
        }
        scored.sort(Comparator.comparingInt((Scored s) -> -s.score).thenComparingInt(s -> s.index));

        List<String> chosenBlocks = new ArrayList<>();
        List<String> chosenTitles = new ArrayList<>();
        int totalChars = 0;
        int limit = Math.min(maxCards, scored.size());
        for (int i = 0; i < limit; i++) {
            Card card = scored.get(i).card;
            String block = "【" + card.title + "】\n" + card.body;
            if (!chosenBlocks.isEmpty() && totalChars + block.length() > maxChars) {
                continue;
            }
            chosenBlocks.add(block);
            chosenTitles.add(card.title);
            totalChars += block.length();
        }
        return new RetrievalResult(String.join("\n", chosenBlocks), chosenTitles);
    }

    private static List<Card> parseMarkdown(String text) {
        List<Card> out = new ArrayList<>();
        String currentTitle = "";
        List<String> currentLines = new ArrayList<>();

        String[] lines = text.split("\\r?\\n");
        for (String line : lines) {
            Matcher m = HEADING.matcher(line);
            if (m.matches()) {
                flushCard(out, currentTitle, currentLines);
                currentTitle = m.group(1).trim();
                currentLines = new ArrayList<>();
            } else if (!currentTitle.isEmpty()) {
                currentLines.add(line);
            }
        }
        flushCard(out, currentTitle, currentLines);
        return out;
    }

    private static void flushCard(List<Card> out, String title, List<String> lines) {
        if (title == null || title.isEmpty() || lines.isEmpty()) {
            return;
        }
        List<String> keywords = new ArrayList<>();
        List<String> bodyLines = new ArrayList<>();
        for (int i = 0; i < lines.size(); i++) {
            String stripped = lines.get(i).trim();
            if (stripped.isEmpty() || stripped.startsWith(">")) {
                continue;
            }
            if (i == 0 || bodyLines.isEmpty()) {
                Matcher m = KW_LINE.matcher(stripped);
                if (m.matches()) {
                    for (String tok : KW_SPLIT.split(m.group(1))) {
                        String t = tok.trim().toLowerCase(Locale.ROOT);
                        if (!t.isEmpty() && !keywords.contains(t)) {
                            keywords.add(t);
                        }
                    }
                    continue;
                }
            }
            bodyLines.add(stripped);
        }
        for (String tok : TITLE_SPLIT.split(title)) {
            String t = tok.trim().toLowerCase(Locale.ROOT);
            if (t.length() >= 2 && !keywords.contains(t)) {
                keywords.add(t);
            }
        }
        if (!bodyLines.isEmpty()) {
            out.add(new Card(title, Collections.unmodifiableList(keywords), String.join("\n", bodyLines)));
        }
    }

    private static String readAssetText(AssetManager assets, String path) {
        try (InputStream in = assets.open(path)) {
            byte[] bytes = StreamUtils.readAllBytes(in);
            String s = new String(bytes, StandardCharsets.UTF_8);
            if (!s.isEmpty() && s.charAt(0) == '\uFEFF') {
                s = s.substring(1);
            }
            return s;
        } catch (IOException e) {
            Log.w(TAG, "Unable to read asset: " + path, e);
            return "";
        }
    }
}

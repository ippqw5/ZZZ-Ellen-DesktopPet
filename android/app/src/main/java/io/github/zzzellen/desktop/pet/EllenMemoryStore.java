package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * L1 long-term memory store compatible with Windows chat/memory.json (version 2 schema).
 */
final class EllenMemoryStore {
    private static final String TAG = "EllenMemoryStore";
    private static final int MAX_ITEMS = 64;

    static final class Item {
        final String id;
        final String category;
        final String key;
        final String value;
        final String source;
        final String updatedAt;

        Item(String id, String category, String key, String value, String source, String updatedAt) {
            this.id = id;
            this.category = category;
            this.key = key;
            this.value = value;
            this.source = source;
            this.updatedAt = updatedAt;
        }
    }

    private static EllenMemoryStore instance;

    static synchronized EllenMemoryStore get(Context context) {
        if (instance == null) {
            instance = new EllenMemoryStore(context.getApplicationContext());
        }
        return instance;
    }

    private final File memoryFile;

    private EllenMemoryStore(Context appContext) {
        this.memoryFile = new File(new File(appContext.getFilesDir(), "chat"), "memory.json");
    }

    synchronized List<Item> list() {
        List<Item> items = new ArrayList<>();
        if (!memoryFile.isFile()) {
            return items;
        }
        try (FileInputStream in = new FileInputStream(memoryFile)) {
            String raw = new String(StreamUtils.readAllBytes(in), StandardCharsets.UTF_8);
            JSONObject root = new JSONObject(raw);
            JSONArray arr = root.optJSONArray("items");
            if (arr == null) {
                return items;
            }
            for (int i = 0; i < arr.length(); i++) {
                JSONObject obj = arr.optJSONObject(i);
                if (obj == null) continue;
                String key = obj.optString("key", "").trim();
                String value = obj.optString("value", "").trim();
                if (key.isEmpty() || value.isEmpty()) continue;
                items.add(new Item(
                        obj.optString("id", "m_" + (i + 1)),
                        obj.optString("category", "preference"),
                        key,
                        value,
                        obj.optString("source", "llm"),
                        obj.optString("updatedAt", "")));
            }
        } catch (Exception e) {
            Log.w(TAG, "Failed to read memory.json", e);
        }
        return items;
    }

    synchronized boolean upsert(String rawKey, String rawValue, String source) {
        String key = normalize(rawKey, 64);
        String value = normalize(rawValue, 240);
        if (key.isEmpty() || value.isEmpty()) {
            return false;
        }
        List<Item> items = list();
        String nowIso = new SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssXXX", Locale.ROOT).format(new Date());
        boolean updated = false;
        for (int i = 0; i < items.size(); i++) {
            Item cur = items.get(i);
            if (cur.key.equalsIgnoreCase(key)) {
                items.set(i, new Item(cur.id, cur.category, key, value, source, nowIso));
                updated = true;
                break;
            }
        }
        if (!updated) {
            items.add(new Item("m_" + System.currentTimeMillis(), "preference", key, value, source, nowIso));
        }
        while (items.size() > MAX_ITEMS) {
            items.remove(0);
        }
        save(items);
        return true;
    }

    synchronized boolean updateById(String id, String rawKey, String rawValue, String source) {
        String key = normalize(rawKey, 64);
        String value = normalize(rawValue, 240);
        if (id == null || id.isEmpty() || key.isEmpty() || value.isEmpty()) {
            return false;
        }
        List<Item> items = list();
        String nowIso = new SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssXXX", Locale.ROOT).format(new Date());
        int targetIdx = -1;
        for (int i = 0; i < items.size(); i++) {
            if (id.equals(items.get(i).id)) {
                targetIdx = i;
                break;
            }
        }
        if (targetIdx < 0) {
            return upsert(key, value, source);
        }
        Item cur = items.get(targetIdx);
        items.set(targetIdx, new Item(cur.id, cur.category, key, value, source, nowIso));
        // Deduplicate if renamed onto another existing key.
        for (int i = items.size() - 1; i >= 0; i--) {
            if (i != targetIdx && items.get(i).key.equalsIgnoreCase(key)) {
                items.remove(i);
            }
        }
        save(items);
        return true;
    }

    synchronized boolean deleteById(String id) {
        if (id == null || id.isEmpty()) {
            return false;
        }
        List<Item> items = list();
        boolean removed = false;
        for (int i = items.size() - 1; i >= 0; i--) {
            if (id.equals(items.get(i).id)) {
                items.remove(i);
                removed = true;
            }
        }
        if (removed) {
            save(items);
        }
        return removed;
    }

    synchronized boolean deleteByKey(String rawKey) {
        String target = normalize(rawKey, 64);
        if (target.isEmpty()) {
            return false;
        }
        List<Item> items = list();
        boolean removed = false;
        for (int i = items.size() - 1; i >= 0; i--) {
            if (items.get(i).key.equalsIgnoreCase(target)) {
                items.remove(i);
                removed = true;
            }
        }
        if (!removed) {
            String lowTarget = target.toLowerCase(Locale.ROOT);
            for (int i = items.size() - 1; i >= 0; i--) {
                String lowKey = items.get(i).key.toLowerCase(Locale.ROOT);
                String lowVal = items.get(i).value.toLowerCase(Locale.ROOT);
                if (lowKey.contains(lowTarget) || lowTarget.contains(lowKey) || lowVal.contains(lowTarget)) {
                    items.remove(i);
                    removed = true;
                    break;
                }
            }
        }
        if (removed) {
            save(items);
        }
        return removed;
    }

    synchronized void clear() {
        save(new ArrayList<>());
    }

    synchronized String formatForPrompt(int maxItems) {
        List<Item> items = list();
        if (items.isEmpty()) {
            return "";
        }
        int start = Math.max(0, items.size() - maxItems);
        StringBuilder sb = new StringBuilder();
        for (int i = start; i < items.size(); i++) {
            if (i > start) sb.append('\n');
            Item item = items.get(i);
            sb.append("- ").append(item.key).append("：").append(item.value);
        }
        return sb.toString();
    }

    private void save(List<Item> items) {
        File parent = memoryFile.getParentFile();
        if (parent != null && !parent.exists()) {
            parent.mkdirs();
        }
        try {
            JSONArray arr = new JSONArray();
            for (Item item : items) {
                JSONObject obj = new JSONObject();
                obj.put("id", item.id);
                obj.put("category", item.category);
                obj.put("key", item.key);
                obj.put("value", item.value);
                obj.put("source", item.source);
                obj.put("updatedAt", item.updatedAt);
                arr.put(obj);
            }
            JSONObject root = new JSONObject();
            root.put("version", 2);
            root.put("items", arr);

            File tmp = new File(parent, "memory.json.tmp");
            try (FileOutputStream out = new FileOutputStream(tmp)) {
                out.write((root.toString(2) + "\n").getBytes(StandardCharsets.UTF_8));
            }
            if (!tmp.renameTo(memoryFile)) {
                try (FileOutputStream out = new FileOutputStream(memoryFile)) {
                    out.write((root.toString(2) + "\n").getBytes(StandardCharsets.UTF_8));
                }
                tmp.delete();
            }
        } catch (IOException | org.json.JSONException e) {
            Log.w(TAG, "Failed to save memory.json", e);
        }
    }

    private static String normalize(String s, int maxLen) {
        if (s == null) return "";
        String collapsed = s.trim().replaceAll("\\s+", " ");
        return collapsed.length() > maxLen ? collapsed.substring(0, maxLen) : collapsed;
    }
}

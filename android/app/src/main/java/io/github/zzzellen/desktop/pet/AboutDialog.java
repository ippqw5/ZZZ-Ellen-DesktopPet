package io.github.zzzellen.desktop.pet;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.view.View;
import android.widget.Button;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

final class AboutDialog {
    private static final String REPOSITORY = "https://github.com/ippqw5/ZZZ-Ellen-DesktopPet";
    private static final String RELEASES = REPOSITORY + "/releases";
    private static final String RELEASES_API = "https://api.github.com/repos/ippqw5/ZZZ-Ellen-DesktopPet/releases";
    private static final int RELEASES_PER_PAGE = 100;
    private static final Pattern APK = Pattern.compile(
            "ZZZ-Ellen-DesktopPet-Android-v([0-9]{1,9}\\.[0-9]{1,9}\\.[0-9]{1,9})(?:-[^.]+)?\\.apk");

    private AboutDialog() {}

    static void show(Activity activity) {
        if (activity.isFinishing() || activity.isDestroyed()) return;
        View content = activity.getLayoutInflater().inflate(R.layout.dialog_about, null);
        TextView version = content.findViewById(R.id.about_version);
        Button repository = content.findViewById(R.id.about_repository);
        TextView status = content.findViewById(R.id.about_update_status);
        Button check = content.findViewById(R.id.about_check_updates);
        Button releases = content.findViewById(R.id.about_releases);
        Uri releasesPage = Uri.parse(RELEASES);
        version.setText(activity.getString(R.string.about_version, BuildConfig.VERSION_NAME));
        repository.setText(activity.getString(R.string.about_github, REPOSITORY));
        repository.setOnClickListener(v -> open(activity, Uri.parse(REPOSITORY)));

        AlertDialog dialog = new AlertDialog.Builder(activity, android.R.style.Theme_Material_Dialog_Alert)
                .setTitle(R.string.about_entry)
                .setIcon(R.mipmap.ic_launcher)
                .setView(content)
                .setPositiveButton(android.R.string.ok, null)
                .create();
        releases.setOnClickListener(v -> open(activity, releasesPage));
        check.setOnClickListener(v -> {
            check.setEnabled(false);
            status.setVisibility(View.VISIBLE);
            status.setText(R.string.about_checking);
            releases.setText(R.string.about_releases);
            releases.setOnClickListener(button -> open(activity, releasesPage));
            new Thread(() -> {
                try {
                    Release latest = latestAndroidRelease();
                    activity.runOnUiThread(() -> {
                        if (!dialog.isShowing() || activity.isDestroyed()) return;
                        check.setEnabled(true);
                        if (latest == null) {
                            status.setText(R.string.about_no_release);
                        } else if (compareVersions(latest.version, BuildConfig.VERSION_NAME) > 0) {
                            status.setText(activity.getString(R.string.about_update_available, latest.version));
                            Uri releasePage = releasesPage.buildUpon().appendPath("tag").appendPath(latest.tag).build();
                            releases.setText(R.string.about_new_release);
                            releases.setOnClickListener(button -> open(activity, releasePage));
                        } else {
                            status.setText(R.string.about_up_to_date);
                        }
                    });
                } catch (IOException | JSONException e) {
                    activity.runOnUiThread(() -> {
                        if (!dialog.isShowing() || activity.isDestroyed()) return;
                        status.setText(R.string.about_check_failed);
                        check.setEnabled(true);
                    });
                }
            }, "ellen-update-check").start();
        });
        dialog.show();
    }

    private static void open(Activity activity, Uri uri) {
        try {
            activity.startActivity(new Intent(Intent.ACTION_VIEW, uri));
        } catch (ActivityNotFoundException | SecurityException e) {
            Toast.makeText(activity, R.string.about_open_failed, Toast.LENGTH_SHORT).show();
        }
    }

    private static JSONArray fetchReleases(int page) throws IOException, JSONException {
        URL url = new URL(RELEASES_API + "?per_page=" + RELEASES_PER_PAGE + "&page=" + page);
        HttpURLConnection connection = (HttpURLConnection) url.openConnection();
        connection.setConnectTimeout(5000);
        connection.setReadTimeout(5000);
        connection.setRequestProperty("Accept", "application/vnd.github+json");
        connection.setRequestProperty("User-Agent", "ZZZ-Ellen-DesktopPet-Android");
        try {
            if (connection.getResponseCode() != HttpURLConnection.HTTP_OK) {
                throw new IOException("GitHub Releases returned an error");
            }
            try (BufferedReader reader = new BufferedReader(
                    new InputStreamReader(connection.getInputStream(), StandardCharsets.UTF_8))) {
                StringBuilder body = new StringBuilder();
                char[] buffer = new char[4096];
                for (int read; (read = reader.read(buffer)) != -1;) {
                    body.append(buffer, 0, read);
                }
                return new JSONArray(body.toString());
            }
        } finally {
            connection.disconnect();
        }
    }

    private static Release latestAndroidRelease() throws IOException, JSONException {
        Release latest = null;
        for (int page = 1; ; page++) {
            JSONArray releases = fetchReleases(page);
            for (int i = 0; i < releases.length(); i++) {
                JSONObject release = releases.getJSONObject(i);
                if (release.getBoolean("draft") || release.getBoolean("prerelease")) continue;
                JSONArray assets = release.getJSONArray("assets");
                for (int j = 0; j < assets.length(); j++) {
                    Matcher apk = APK.matcher(assets.getJSONObject(j).getString("name"));
                    if (!apk.matches()) continue;
                    String version = apk.group(1);
                    if (latest == null || compareVersions(version, latest.version) > 0) {
                        latest = new Release(version, release.getString("tag_name"));
                    }
                }
            }
            if (releases.length() < RELEASES_PER_PAGE) return latest;
        }
    }

    private static int compareVersions(String left, String right) {
        String[] leftParts = left.split("\\.");
        String[] rightParts = right.split("\\.");
        for (int i = 0; i < leftParts.length; i++) {
            int comparison = Integer.compare(Integer.parseInt(leftParts[i]), Integer.parseInt(rightParts[i]));
            if (comparison != 0) return comparison;
        }
        return 0;
    }

    private static final class Release {
        final String version;
        final String tag;

        Release(String version, String tag) {
            this.version = version;
            this.tag = tag;
        }
    }
}

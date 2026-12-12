package io.github.zzzellen.desktop.pet;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;

/**
 * Minimal zero-dependency ContentProvider exposing a single temp JPEG file for
 * ACTION_IMAGE_CAPTURE so the system camera can save full-resolution photos cleanly.
 */
public final class EllenPhotoProvider extends ContentProvider {
    static final String AUTHORITY = "io.github.zzzellen.desktop.pet.photo";
    private static final String CAPTURE_PATH = "capture.jpg";

    static Uri createCaptureUri(Context context) throws IOException {
        File file = captureFile(context);
        File parent = file.getParentFile();
        if (parent != null && !parent.exists()) {
            parent.mkdirs();
        }
        if (file.exists()) {
            file.delete();
        }
        file.createNewFile();
        return new Uri.Builder()
                .scheme("content")
                .authority(AUTHORITY)
                .appendPath(CAPTURE_PATH)
                .build();
    }

    static File captureFile(Context context) {
        return new File(new File(context.getCacheDir(), "camera"), "ellen_capture.jpg");
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (uri == null || !CAPTURE_PATH.equals(uri.getLastPathSegment())) {
            throw new FileNotFoundException("Unsupported URI: " + uri);
        }
        Context ctx = getContext();
        if (ctx == null) {
            throw new FileNotFoundException("No context");
        }
        File file = captureFile(ctx);
        File parent = file.getParentFile();
        if (parent != null && !parent.exists()) {
            parent.mkdirs();
        }
        int pfdMode = ParcelFileDescriptor.parseMode(mode);
        return ParcelFileDescriptor.open(file, pfdMode);
    }

    @Override
    public String getType(Uri uri) {
        return "image/jpeg";
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        Context ctx = getContext();
        File file = ctx != null ? captureFile(ctx) : null;
        String[] cols = projection != null ? projection : new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        MatrixCursor cursor = new MatrixCursor(cols, 1);
        Object[] row = new Object[cols.length];
        for (int i = 0; i < cols.length; i++) {
            if (OpenableColumns.DISPLAY_NAME.equals(cols[i])) {
                row[i] = CAPTURE_PATH;
            } else if (OpenableColumns.SIZE.equals(cols[i])) {
                row[i] = file != null ? file.length() : 0L;
            }
        }
        cursor.addRow(row);
        return cursor;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        return null;
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        return 0;
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        return 0;
    }
}

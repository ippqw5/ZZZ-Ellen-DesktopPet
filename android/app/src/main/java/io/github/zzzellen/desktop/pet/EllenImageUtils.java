package io.github.zzzellen.desktop.pet;

import android.content.ContentResolver;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Matrix;
import android.media.ExifInterface;
import android.net.Uri;
import android.util.Base64;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * Memory-safe image loader, EXIF auto-rotator, downscaler, and JPEG/Base64 compressor
 * for uploading gallery photos or camera captures to multimodal LLMs.
 */
final class EllenImageUtils {
    static final int DEFAULT_MAX_SIDE = 1024;
    static final int DEFAULT_JPEG_QUALITY = 78;
    private static final int MAX_PREVIEW_SIDE = 360;
    private static final int MAX_TARGET_BYTES = 360 * 1024;

    static final class CompressedImage {
        final String dataUri;
        final Bitmap preview;
        final int width;
        final int height;
        final int jpegBytes;

        CompressedImage(String dataUri, Bitmap preview, int width, int height, int jpegBytes) {
            this.dataUri = dataUri;
            this.preview = preview;
            this.width = width;
            this.height = height;
            this.jpegBytes = jpegBytes;
        }

        String summary() {
            int kb = Math.max(1, Math.round(jpegBytes / 1024f));
            return width + "×" + height + " · " + kb + " KB";
        }
    }

    private EllenImageUtils() {}

    static CompressedImage compressFromUri(Context context, Uri uri) throws IOException {
        return compressFromUri(context, uri, DEFAULT_MAX_SIDE, DEFAULT_JPEG_QUALITY);
    }

    static CompressedImage compressFromUri(Context context, Uri uri, int maxSidePx, int jpegQuality)
            throws IOException {
        if (uri == null) {
            throw new IOException("图片地址无效");
        }
        ContentResolver resolver = context.getContentResolver();

        BitmapFactory.Options bounds = new BitmapFactory.Options();
        bounds.inJustDecodeBounds = true;
        try (InputStream in = resolver.openInputStream(uri)) {
            if (in == null) {
                throw new IOException("无法读取图片");
            }
            BitmapFactory.decodeStream(in, null, bounds);
        }
        if (bounds.outWidth <= 0 || bounds.outHeight <= 0) {
            throw new IOException("不支持的图片格式");
        }

        int sampleSize = 1;
        int longest = Math.max(bounds.outWidth, bounds.outHeight);
        while ((longest / (sampleSize * 2)) >= maxSidePx) {
            sampleSize *= 2;
        }

        BitmapFactory.Options decodeOpts = new BitmapFactory.Options();
        decodeOpts.inSampleSize = sampleSize;
        decodeOpts.inPreferredConfig = Bitmap.Config.ARGB_8888;
        Bitmap decoded;
        try (InputStream in = resolver.openInputStream(uri)) {
            if (in == null) {
                throw new IOException("无法打开图片流");
            }
            decoded = BitmapFactory.decodeStream(in, null, decodeOpts);
        }
        if (decoded == null) {
            throw new IOException("图片解码失败");
        }

        int orientation = readExifOrientation(resolver, uri);
        Bitmap oriented = applyExifOrientation(decoded, orientation);
        if (oriented != decoded) {
            decoded.recycle();
        }

        return compressBitmap(oriented, maxSidePx, jpegQuality, true);
    }

    static CompressedImage compressBitmap(Bitmap source) {
        return compressBitmap(source, DEFAULT_MAX_SIDE, DEFAULT_JPEG_QUALITY, false);
    }

    static CompressedImage compressBitmap(Bitmap source, int maxSidePx, int jpegQuality, boolean recycleSource) {
        Bitmap resized = scaleDown(source, maxSidePx);
        if (resized != source && recycleSource) {
            source.recycle();
        }

        ByteArrayOutputStream baos = new ByteArrayOutputStream();
        int quality = jpegQuality;
        resized.compress(Bitmap.CompressFormat.JPEG, quality, baos);
        if (baos.size() > MAX_TARGET_BYTES && quality > 62) {
            baos.reset();
            resized.compress(Bitmap.CompressFormat.JPEG, 62, baos);
        }
        byte[] jpeg = baos.toByteArray();
        String b64 = Base64.encodeToString(jpeg, Base64.NO_WRAP);
        String dataUri = "data:image/jpeg;base64," + b64;

        Bitmap preview = scaleDown(resized, MAX_PREVIEW_SIDE);
        int finalW = resized.getWidth();
        int finalH = resized.getHeight();
        if (preview != resized) {
            if (resized != source || recycleSource) {
                resized.recycle();
            }
        } else if (!recycleSource && preview == source) {
            preview = source.copy(Bitmap.Config.ARGB_8888, false);
        }

        return new CompressedImage(dataUri, preview, finalW, finalH, jpeg.length);
    }

    private static int readExifOrientation(ContentResolver resolver, Uri uri) {
        try (InputStream in = resolver.openInputStream(uri)) {
            if (in == null) return ExifInterface.ORIENTATION_NORMAL;
            ExifInterface exif = new ExifInterface(in);
            return exif.getAttributeInt(ExifInterface.TAG_ORIENTATION, ExifInterface.ORIENTATION_NORMAL);
        } catch (Throwable ignored) {
            return ExifInterface.ORIENTATION_NORMAL;
        }
    }

    private static Bitmap applyExifOrientation(Bitmap src, int orientation) {
        Matrix m = new Matrix();
        switch (orientation) {
            case ExifInterface.ORIENTATION_ROTATE_90 -> m.postRotate(90);
            case ExifInterface.ORIENTATION_ROTATE_180 -> m.postRotate(180);
            case ExifInterface.ORIENTATION_ROTATE_270 -> m.postRotate(270);
            case ExifInterface.ORIENTATION_FLIP_HORIZONTAL -> m.postScale(-1, 1);
            case ExifInterface.ORIENTATION_FLIP_VERTICAL -> m.postScale(1, -1);
            case ExifInterface.ORIENTATION_TRANSPOSE -> {
                m.postRotate(90);
                m.postScale(-1, 1);
            }
            case ExifInterface.ORIENTATION_TRANSVERSE -> {
                m.postRotate(270);
                m.postScale(-1, 1);
            }
            default -> {
                return src;
            }
        }
        return Bitmap.createBitmap(src, 0, 0, src.getWidth(), src.getHeight(), m, true);
    }

    private static Bitmap scaleDown(Bitmap src, int maxSide) {
        int w = src.getWidth();
        int h = src.getHeight();
        int longest = Math.max(w, h);
        if (longest <= maxSide) {
            return src;
        }
        float ratio = (float) maxSide / longest;
        int nw = Math.max(1, Math.round(w * ratio));
        int nh = Math.max(1, Math.round(h * ratio));
        return Bitmap.createScaledBitmap(src, nw, nh, true);
    }
}

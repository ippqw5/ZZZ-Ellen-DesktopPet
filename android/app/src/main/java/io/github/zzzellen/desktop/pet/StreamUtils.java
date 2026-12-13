package io.github.zzzellen.desktop.pet;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;

final class StreamUtils {
    private StreamUtils() {}

    // InputStream.readAllBytes() requires Android 13 (API 33).
    static byte[] readAllBytes(InputStream input) throws IOException {
        ByteArrayOutputStream output = new ByteArrayOutputStream();
        byte[] buffer = new byte[8192];
        int count;
        while ((count = input.read(buffer)) != -1) {
            output.write(buffer, 0, count);
        }
        return output.toByteArray();
    }
}

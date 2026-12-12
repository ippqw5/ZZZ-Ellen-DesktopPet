package io.github.zzzellen.desktop.pet;

import android.icu.text.MessageFormat;

import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

final class SpokenNumberFormatter {
    private static final Pattern HAN = Pattern.compile("\\p{IsHan}");
    private static final Pattern LATIN = Pattern.compile("[A-Za-z]");
    private static final Pattern NUMBER = Pattern.compile(
            "((?<![A-Za-z0-9])[+−-])?([0-9]{1,3}(?:,[0-9]{3})+(?![0-9])|[0-9]+)"
                    + "((?:\\.[0-9]+)*)(%)?");

    private SpokenNumberFormatter() {}

    static String expandNumbers(String text) {
        StringBuilder narrow = new StringBuilder(text.length());
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            narrow.append(c >= '！' && c <= '～' ? (char) (c - 0xFEE0) : c);
        }
        Matcher numbers = NUMBER.matcher(narrow);
        if (!numbers.find()) {
            return narrow.toString();
        }

        boolean chinese = HAN.matcher(narrow).find() || !LATIN.matcher(narrow).find();
        String separator = chinese ? "" : " ";
        MessageFormat spellout = new MessageFormat("{0,spellout}", Locale.US);
        if (chinese) {
            spellout = new MessageFormat("{0,spellout,%spellout-cardinal}", Locale.SIMPLIFIED_CHINESE);
        }
        StringBuilder spoken = new StringBuilder(narrow.length());
        int end = 0;
        do {
            spoken.append(narrow, end, numbers.start());
            if (numbers.start() > 0 && isAsciiLetter(narrow.charAt(numbers.start() - 1))) {
                spoken.append(' ');
            }
            String sign = numbers.group(1);
            boolean percent = numbers.group(4) != null;
            if (sign != null) {
                spoken.append(sign.equals("+") ? (chinese ? "正" : "plus ") : (chinese ? "负" : "minus "));
            }
            if (percent && chinese) {
                spoken.append("百分之");
            }

            String integer = numbers.group(2).replace(",", "");
            if (integer.length() > 15 || (integer.length() > 1 && integer.charAt(0) == '0')) {
                appendDigits(spoken, integer, separator, spellout);
            } else {
                spoken.append(spellout.format(new Object[]{Long.parseLong(integer)}));
            }
            String fraction = numbers.group(3);
            for (String part : fraction.split("\\.")) {
                if (!part.isEmpty()) {
                    spoken.append(chinese ? "点" : " point ");
                    appendDigits(spoken, part, separator, spellout);
                }
            }
            if (percent && !chinese) {
                spoken.append(" percent");
            }
            end = numbers.end();
            if (end < narrow.length() && isAsciiLetter(narrow.charAt(end))) {
                spoken.append(' ');
            }
        } while (numbers.find());
        return spoken.append(narrow, end, narrow.length()).toString();
    }

    private static void appendDigits(StringBuilder spoken, String digits, String separator, MessageFormat spellout) {
        for (int i = 0; i < digits.length(); i++) {
            if (i > 0) {
                spoken.append(separator);
            }
            spoken.append(spellout.format(new Object[]{digits.charAt(i) - '0'}));
        }
    }

    private static boolean isAsciiLetter(char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    }
}

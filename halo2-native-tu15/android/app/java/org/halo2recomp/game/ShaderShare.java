package org.halo2recomp.game;

import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileWriter;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.util.ArrayList;
import java.util.HashSet;

/* Sharing new shaders with the project (as Hunter Redeemer's shader_share.cpp does on PC): when the player has said
 * yes (share_shaders in settings.txt; asked once, about a minute after the start, in the settings menu's style; the
 * menu's "Share new shaders" row changes it), the combiner shader keys this device has built that the APK's list
 * lacks are posted in the background to the project's Google Form. Its responses are read by
 * scripts/android_shaders.py (a downloaded .csv, or the sheet's published CSV link), which adds them to
 * android/shader_keys_android.bin for the next APK.
 *
 * A post is the form's one field: a layout line ("H2SHKEY1 <key size>") and up to ~30,000 characters of
 * "H2K1 <base64>" lines, the format of the log's [SHADER-KEY] lines (so a log sent another way reads the same). A key
 * is the GPU combiner state a shader is generated from: no names, paths or hardware details. Only keys made with the
 * reversed depth (the Android renderer's) are sent. Keys sent are remembered in data/shader-cache/keys_shared.txt (a
 * hash each), so each goes once; a failed post is tried again later. Nothing is sent without a yes.
 *
 * Test settings (env.txt): H2_SHARE_URL / H2_SHARE_FIELD stand in for the form, H2_SHARE_EVERY (seconds between
 * posts), H2_SHARE_ASK (seconds after the start before the question; 0 = never ask). */
final class ShaderShare implements Runnable {
    private static final String TAG = "H2share";
    private static final String FORM_URL =
            "https://docs.google.com/forms/d/e/1FAIpQLSf8-sGMRkzjeU-gXsbqvc7LE7mCijcyHBk2owFgKpt5vaBMzQ/formResponse";
    private static final String FIELD = "entry.1930389657";
    private static final int KEY_SIZE = 188;            /* GpuRcKey */
    private static final int WBUF_OFFSET = 176;         /* GpuRcKey.wbuffer */
    private static final int RZ_BIT = 0x10000;
    private static final int POST_CHARS = 30000;        /* a Sheets cell holds 50,000 */
    private static final int FIRST = 20, EVERY = 300, RETRY = 900;

    private static Thread sThread;
    private static boolean sQuietSaid;

    static synchronized void start() {
        if (sThread != null) return;
        sThread = new Thread(new ShaderShare(), "shader-share");
        sThread.setPriority(Thread.MIN_PRIORITY);
        sThread.setDaemon(true);
        sThread.start();
    }

    private static String env(String name, String fallback) {
        String v = android.system.Os.getenv(name);
        return v != null && !v.isEmpty() ? v : fallback;
    }

    private static int envInt(String name, int fallback) {
        try { return Integer.parseInt(env(name, Integer.toString(fallback))); }
        catch (NumberFormatException e) { return fallback; }
    }

    private static long fnv(byte[] b, int off, int n) {
        long h = 0xcbf29ce484222325L;
        for (int i = 0; i < n; i++) h = (h ^ (b[off + i] & 0xff)) * 0x100000001b3L;
        return h;
    }

    private static byte[] readAll(File f) {
        if (!f.isFile()) return null;
        try (FileInputStream in = new FileInputStream(f)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream((int) Math.min(f.length(), 1 << 24));
            byte[] buf = new byte[65536];
            for (int n; (n = in.read(buf)) > 0;) out.write(buf, 0, n);
            return out.toByteArray();
        } catch (Exception e) {
            return null;
        }
    }

    /* the keys of a key list (16-byte header, key size at 8), as offsets into it; empty for another layout */
    private static int[] keyOffsets(byte[] b) {
        if (b == null || b.length < 16) return new int[0];
        int size = (b[8] & 0xff) | (b[9] & 0xff) << 8 | (b[10] & 0xff) << 16 | (b[11] & 0xff) << 24;
        if (size != KEY_SIZE) return new int[0];
        int n = (b.length - 16) / KEY_SIZE;
        int[] o = new int[n];
        for (int i = 0; i < n; i++) o[i] = 16 + i * KEY_SIZE;
        return o;
    }

    private static boolean reversedDepth(byte[] b, int at) {
        int w = (b[at + WBUF_OFFSET] & 0xff) | (b[at + WBUF_OFFSET + 1] & 0xff) << 8 |
                (b[at + WBUF_OFFSET + 2] & 0xff) << 16 | (b[at + WBUF_OFFSET + 3] & 0xff) << 24;
        return (w & RZ_BIT) != 0;
    }

    private static HashSet<Long> readSent(File f) {
        HashSet<Long> sent = new HashSet<>();
        byte[] b = readAll(f);
        if (b == null) return sent;
        for (String line : new String(b).split("\n")) {
            line = line.trim();
            if (line.length() == 16)
                try { sent.add(Long.parseUnsignedLong(line, 16)); } catch (NumberFormatException e) { }
        }
        return sent;
    }

    private static void markSent(File f, ArrayList<Long> hashes) {
        try (FileWriter w = new FileWriter(f, true)) {
            for (long h : hashes) w.write(String.format("%016x\n", h));
        } catch (Exception e) {
            Log.w(TAG, "keys_shared.txt: " + e);
        }
    }

    /* one form post; the HTTP status (0: no answer) */
    private static int post(String payload) {
        HttpURLConnection c = null;
        try {
            byte[] body = (env("H2_SHARE_FIELD", FIELD) + "=" + URLEncoder.encode(payload, "UTF-8")).getBytes("UTF-8");
            c = (HttpURLConnection) new URL(env("H2_SHARE_URL", FORM_URL)).openConnection();
            c.setConnectTimeout(15000);
            c.setReadTimeout(30000);
            c.setDoOutput(true);
            c.setRequestMethod("POST");
            c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded");
            c.setFixedLengthStreamingMode(body.length);
            try (OutputStream o = c.getOutputStream()) { o.write(body); }
            return c.getResponseCode();
        } catch (Exception e) {
            Log.w(TAG, "post: " + e);
            return 0;
        } finally {
            if (c != null) c.disconnect();
        }
    }

    private static int setting(String name) {
        try { return MainActivity.nativeSettingValue(name); } catch (Throwable t) { return -1; }
    }

    /* Sends what is new; false when a post failed. */
    private static boolean sendNew(File dir, HashSet<Long> sent, File sentFile) {
        byte[] seed = readAll(new File(dir, "shader_keys.bin"));
        for (int at : keyOffsets(seed)) sent.add(fnv(seed, at, KEY_SIZE));     /* the APK has these */
        byte[] mine = readAll(new File(dir, "data/shader-cache/keys.bin"));
        ArrayList<String> lines = new ArrayList<>();
        ArrayList<Long> hashes = new ArrayList<>();
        for (int at : keyOffsets(mine)) {
            if (!reversedDepth(mine, at)) continue;
            long h = fnv(mine, at, KEY_SIZE);
            if (sent.contains(h) || hashes.contains(h)) continue;
            byte[] k = new byte[KEY_SIZE];
            System.arraycopy(mine, at, k, 0, KEY_SIZE);
            lines.add("H2K1 " + android.util.Base64.encodeToString(k, android.util.Base64.NO_WRAP));
            hashes.add(h);
        }
        if (lines.isEmpty() && !sQuietSaid) {
            sQuietSaid = true;
            Log.i(TAG, "nothing new to send (" + keyOffsets(mine).length + " shaders here, all known)");
        }
        int done = 0;
        while (done < lines.size()) {
            StringBuilder p = new StringBuilder("H2SHKEY1 " + KEY_SIZE);
            int end = done;
            while (end < lines.size() && (end == done || p.length() + lines.get(end).length() + 1 < POST_CHARS))
                p.append('\n').append(lines.get(end++));
            int status = post(p.toString());
            if (status != 200) {
                Log.i(TAG, "sending " + (lines.size() - done) + " new shaders failed (HTTP " + status + "), trying again later");
                return false;
            }
            ArrayList<Long> part = new ArrayList<>(hashes.subList(done, end));
            markSent(sentFile, part);
            sent.addAll(part);
            Log.i(TAG, "sent " + part.size() + " new shader" + (part.size() == 1 ? "" : "s"));
            done = end;
        }
        return true;
    }

    @Override
    public void run() {
        try {
            String d = "";
            for (int i = 0; i < 120 && d.isEmpty(); i++) {      /* the game sets H2_DIR as it starts */
                Thread.sleep(1000);
                try { d = MainActivity.nativeInstallDir(); } catch (Throwable t) { d = ""; }
            }
            if (d.isEmpty()) return;
            File dir = new File(d);
            File sentFile = new File(dir, "data/shader-cache/keys_shared.txt");
            HashSet<Long> sent = readSent(sentFile);
            int askAt = envInt("H2_SHARE_ASK", 60), every = envInt("H2_SHARE_EVERY", EVERY);
            long started = System.currentTimeMillis(), next = started + FIRST * 1000L;
            boolean asked = false;
            for (;;) {
                Thread.sleep(5000);
                long now = System.currentTimeMillis();
                if (!asked && askAt > 0 && setting("share_asked") == 0 && now - started >= askAt * 1000L)
                    asked = MainActivity.askShareShaders();             /* again later while another menu is open */
                if (setting("share_shaders") != 1) {
                    next = Math.max(next, now + 5000);                  /* soon after it is turned on */
                    continue;
                }
                if (now < next) continue;
                next = now + (sendNew(dir, sent, sentFile) ? every : RETRY) * 1000L;
            }
        } catch (InterruptedException e) {
            /* the app is closing */
        }
    }
}

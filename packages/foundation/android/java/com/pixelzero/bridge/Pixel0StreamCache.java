package com.pixelzero.bridge;

import android.content.Context;
import android.util.Base64;

import java.io.BufferedInputStream;
import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Pixel0 Sliding-Window RAM + Disk-Backed Local HTTP/HLS Stream Cache Proxy.
 *
 * - Keeps only a bounded ~8 MB (~10s) sliding window in RAM (LRU evicted as playhead advances).
 * - Persists downloaded chunks/segments to bounded 150 MB LRU device cache storage.
 * - Prefetches upcoming chunks/HLS segments in parallel so playback never stalls on slow origins.
 */
public final class Pixel0StreamCache {
    private static final int CHUNK_SIZE = 2 * 1024 * 1024;      // 2 MB chunks (4x fewer TLS handshakes for 1080p60)
    private static final int MAX_RAM_CHUNKS = 12;              // ~24 MB sliding RAM window (~10-15s of 1080p60)
    private static final int PREFETCH_AHEAD_CHUNKS = 8;        // 16 MB proactive lookahead across 4 workers
    private static final long MAX_DISK_CACHE_BYTES = 300L * 1024L * 1024L; // 300 MB persistent LRU disk cap

    private static final Pixel0StreamCache INSTANCE = new Pixel0StreamCache();

    private ServerSocket serverSocket;
    private int port = 0;
    private File cacheRoot;
    private final ExecutorService clientPool = Executors.newCachedThreadPool();
    private final ExecutorService prefetchPool = Executors.newFixedThreadPool(4);
    private final ConcurrentHashMap<String, StreamMeta> streams = new ConcurrentHashMap<>();
    private final ConcurrentHashMap<String, Object> inFlightLocks = new ConcurrentHashMap<>();
    private final ConcurrentHashMap<String, List<String>> hlsNextSegments = new ConcurrentHashMap<>();
    private final ConcurrentHashMap<String, String> hlsSegToStreamHash = new ConcurrentHashMap<>();
    private volatile String activeStreamHash = null;
    private final AtomicInteger tokenGen = new AtomicInteger(1);

    // Bounded sliding-window RAM cache (evicts oldest chunks automatically)
    private final LinkedHashMap<String, byte[]> ramWindow = new LinkedHashMap<String, byte[]>(32, 0.75f, true) {
        @Override
        protected boolean removeEldestEntry(Map.Entry<String, byte[]> eldest) {
            return size() > MAX_RAM_CHUNKS;
        }
    };

    private static final class StreamMeta {
        final String url;
        final String urlHash;
        final File dir;
        volatile long contentLength = -1;
        volatile String contentType = "video/mp4";
        volatile boolean supportsRange = true;
        volatile boolean probed = false;

        StreamMeta(String url, String hash, File dir) {
            this.url = url;
            this.urlHash = hash;
            this.dir = dir;
        }
    }

    public static Pixel0StreamCache get() {
        return INSTANCE;
    }

    public synchronized void ensureStarted(Context ctx) {
        if (cacheRoot == null && ctx != null) {
            cacheRoot = new File(ctx.getCacheDir(), "pz_video_cache");
            if (!cacheRoot.exists()) cacheRoot.mkdirs();
        }
        if (serverSocket != null && !serverSocket.isClosed()) return;
        try {
            serverSocket = new ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"));
            port = serverSocket.getLocalPort();
            Thread acceptThread = new Thread(this::acceptLoop, "Pixel0StreamProxy");
            acceptThread.setDaemon(true);
            acceptThread.start();
        } catch (IOException ignored) {}
    }

    public String proxyUrl(Context ctx, String remoteUrl) {
        ensureStarted(ctx);
        if (port <= 0 || remoteUrl == null) return remoteUrl;
        String lower = remoteUrl.toLowerCase(Locale.ROOT);
        boolean isHls = lower.contains(".m3u8");
        if (isHls) {
            String hash = sha1Hex(remoteUrl);
            activeStreamHash = hash;
            String enc = Base64.encodeToString(remoteUrl.getBytes(StandardCharsets.UTF_8),
                                               Base64.URL_SAFE | Base64.NO_WRAP);
            return "http://127.0.0.1:" + port + "/hls/playlist.m3u8?u=" + enc;
        }
        String token = "s" + tokenGen.getAndIncrement();
        String hash = sha1Hex(remoteUrl);
        activeStreamHash = hash;
        File dir = new File(cacheRoot, hash);
        if (!dir.exists()) dir.mkdirs();
        StreamMeta meta = new StreamMeta(remoteUrl, hash, dir);
        streams.put(token, meta);
        return "http://127.0.0.1:" + port + "/vod/" + token + "/video.mp4";
    }

    public void clearCacheForUrl(String remoteUrl) {
        if (remoteUrl == null || remoteUrl.isEmpty() || cacheRoot == null) return;
        String hash = sha1Hex(remoteUrl);
        synchronized (ramWindow) {
            ramWindow.entrySet().removeIf(e -> e.getKey().startsWith(hash + "_") || e.getKey().startsWith("hls_" + hash + "_"));
        }
        deleteRecursive(new File(cacheRoot, hash));
        deleteRecursive(new File(cacheRoot, "hls_" + hash));
    }

    private static void deleteRecursive(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File c : children) deleteRecursive(c);
            }
        }
        f.delete();
    }

    private void acceptLoop() {
        while (serverSocket != null && !serverSocket.isClosed()) {
            try {
                final Socket sock = serverSocket.accept();
                sock.setTcpNoDelay(true);
                sock.setSoTimeout(20000);
                clientPool.submit(() -> handleClient(sock));
            } catch (IOException e) {
                break;
            }
        }
    }

    private void handleClient(Socket sock) {
        try (Socket s = sock) {
            BufferedReader br = new BufferedReader(new InputStreamReader(s.getInputStream(), StandardCharsets.US_ASCII));
            String reqLine = br.readLine();
            if (reqLine == null || reqLine.isEmpty()) return;
            String[] parts = reqLine.split(" ");
            if (parts.length < 2) return;
            String method = parts[0];
            String target = parts[1];

            String rangeHeader = null;
            String line;
            while ((line = br.readLine()) != null && !line.isEmpty()) {
                int col = line.indexOf(':');
                if (col > 0) {
                    String k = line.substring(0, col).trim().toLowerCase(Locale.ROOT);
                    if ("range".equals(k)) rangeHeader = line.substring(col + 1).trim();
                }
            }

            OutputStream out = s.getOutputStream();
            if (target.startsWith("/vod/")) {
                handleVodRequest(method, target, rangeHeader, out);
            } else if (target.startsWith("/hls/") && target.contains("?u=")) {
                String enc = target.substring(target.indexOf("?u=") + 3);
                String url = new String(Base64.decode(enc, Base64.URL_SAFE), StandardCharsets.UTF_8);
                handleHlsRequest(method, url, out);
            } else {
                writeSimpleError(out, 404, "Not Found");
            }
        } catch (Throwable ignored) {}
    }

    private void handleVodRequest(String method, String target, String rangeHeader, OutputStream out) throws IOException {
        // /vod/<token>/video.mp4
        String rest = target.substring("/vod/".length());
        int slash = rest.indexOf('/');
        String token = (slash > 0) ? rest.substring(0, slash) : rest;
        StreamMeta meta = streams.get(token);
        if (meta == null) {
            writeSimpleError(out, 404, "Unknown stream");
            return;
        }
        probeVodIfNeeded(meta);
        long totalLen = meta.contentLength;
        if (totalLen <= 0) {
            // Fallback direct pass-through when server doesn't report Content-Length
            proxyDirect(meta.url, out);
            return;
        }

        long start = 0;
        long end = totalLen - 1;
        boolean partial = false;
        if (rangeHeader != null && rangeHeader.startsWith("bytes=")) {
            partial = true;
            String spec = rangeHeader.substring("bytes=".length());
            int dash = spec.indexOf('-');
            if (dash >= 0) {
                String s1 = spec.substring(0, dash).trim();
                String s2 = spec.substring(dash + 1).trim();
                if (!s1.isEmpty()) start = Long.parseLong(s1);
                if (!s2.isEmpty()) end = Long.parseLong(s2);
            }
            if (start < 0) start = 0;
            if (end >= totalLen) end = totalLen - 1;
            if (start > end) {
                writeSimpleError(out, 416, "Range Not Satisfiable");
                return;
            }
        }

        long sendLen = (end - start) + 1;
        StringBuilder hdr = new StringBuilder();
        if (partial) {
            hdr.append("HTTP/1.1 206 Partial Content\r\n");
            hdr.append("Content-Range: bytes ").append(start).append('-').append(end).append('/').append(totalLen).append("\r\n");
        } else {
            hdr.append("HTTP/1.1 200 OK\r\n");
        }
        hdr.append("Content-Type: ").append(meta.contentType).append("\r\n");
        hdr.append("Accept-Ranges: bytes\r\n");
        hdr.append("Content-Length: ").append(sendLen).append("\r\n");
        hdr.append("Connection: close\r\n\r\n");
        out.write(hdr.toString().getBytes(StandardCharsets.US_ASCII));
        out.flush();

        if ("HEAD".equalsIgnoreCase(method)) return;

        long cursor = start;
        while (cursor <= end) {
            int chunkIdx = (int) (cursor / CHUNK_SIZE);
            int offsetInChunk = (int) (cursor % CHUNK_SIZE);

            // Schedule sliding-window prefetch ahead of the active playhead
            scheduleVodPrefetch(meta, chunkIdx + 1);

            byte[] chunk = fetchOrLoadVodChunk(meta, chunkIdx);
            if (chunk == null || offsetInChunk >= chunk.length) break;
            int avail = chunk.length - offsetInChunk;
            int toWrite = (int) Math.min(avail, (end - cursor) + 1);
            out.write(chunk, offsetInChunk, toWrite);
            cursor += toWrite;
        }
        out.flush();
    }

    private void scheduleVodPrefetch(final StreamMeta meta, final int firstChunkIdx) {
        if (meta.contentLength <= 0) return;
        final int totalChunks = (int) ((meta.contentLength + CHUNK_SIZE - 1) / CHUNK_SIZE);
        for (int i = 0; i < PREFETCH_AHEAD_CHUNKS; i++) {
            final int idx = firstChunkIdx + i;
            if (idx >= totalChunks) break;
            final String key = meta.urlHash + "_" + idx;
            synchronized (ramWindow) {
                if (ramWindow.containsKey(key)) continue;
            }
            File diskFile = new File(meta.dir, "c_" + idx + ".bin");
            if (diskFile.exists() && diskFile.length() > 0) continue;
            prefetchPool.submit(() -> fetchOrLoadVodChunk(meta, idx));
        }
    }

    private byte[] fetchOrLoadVodChunk(StreamMeta meta, int chunkIdx) {
        String key = meta.urlHash + "_" + chunkIdx;
        synchronized (ramWindow) {
            byte[] cached = ramWindow.get(key);
            if (cached != null) return cached;
        }

        Object lock = inFlightLocks.computeIfAbsent(key, k -> new Object());
        synchronized (lock) {
            synchronized (ramWindow) {
                byte[] cached = ramWindow.get(key);
                if (cached != null) return cached;
            }

            File diskFile = new File(meta.dir, "c_" + chunkIdx + ".bin");
            if (diskFile.exists() && diskFile.length() > 0) {
                byte[] data = readFileBytes(diskFile);
                if (data != null && data.length > 0) {
                    synchronized (ramWindow) { ramWindow.put(key, data); }
                    return data;
                }
            }

            long rangeStart = (long) chunkIdx * CHUNK_SIZE;
            long rangeEnd = Math.min(meta.contentLength - 1, rangeStart + CHUNK_SIZE - 1);
            if (rangeStart > rangeEnd) return null;

            byte[] downloaded = downloadRangeWithRetry(meta.url, rangeStart, rangeEnd);
            if (downloaded != null && downloaded.length > 0) {
                writeFileBytesAtomic(diskFile, downloaded);
                synchronized (ramWindow) { ramWindow.put(key, downloaded); }
                trimDiskCacheIfNeeded();
            }
            return downloaded;
        }
    }

    private void probeVodIfNeeded(StreamMeta meta) {
        if (meta.probed) return;
        synchronized (meta) {
            if (meta.probed) return;
            HttpURLConnection conn = null;
            try {
                conn = openConn(meta.url);
                conn.setRequestProperty("Range", "bytes=0-0");
                int code = conn.getResponseCode();
                String ct = conn.getContentType();
                if (ct != null && !ct.isEmpty()) meta.contentType = ct;
                String cr = conn.getHeaderField("Content-Range");
                if (code == 206 && cr != null && cr.contains("/")) {
                    String totalStr = cr.substring(cr.lastIndexOf('/') + 1).trim();
                    if (!"*".equals(totalStr)) {
                        meta.contentLength = Long.parseLong(totalStr);
                        meta.supportsRange = true;
                    }
                } else {
                    long cl = conn.getContentLengthLong();
                    if (cl > 0) meta.contentLength = cl;
                }
            } catch (Throwable ignored) {
            } finally {
                if (conn != null) conn.disconnect();
                meta.probed = true;
            }
        }
    }

    private void handleHlsRequest(String method, String remoteUrl, OutputStream out) throws IOException {
        String lower = remoteUrl.toLowerCase(Locale.ROOT);
        boolean isPlaylist = lower.contains(".m3u8");
        if (isPlaylist) {
            HttpURLConnection conn = null;
            try {
                conn = openConn(remoteUrl);
                int code = conn.getResponseCode();
                if (code >= 400) {
                    writeSimpleError(out, code, "Upstream HLS error");
                    return;
                }
                URL finalUrl = conn.getURL();
                String raw = new String(readAllBytes(conn.getInputStream()), StandardCharsets.UTF_8);
                String rewritten = rewriteM3u8(finalUrl, raw);
                byte[] body = rewritten.getBytes(StandardCharsets.UTF_8);
                String hdr = "HTTP/1.1 200 OK\r\n" +
                             "Content-Type: application/vnd.apple.mpegurl\r\n" +
                             "Content-Length: " + body.length + "\r\n" +
                             "Connection: close\r\n\r\n";
                out.write(hdr.getBytes(StandardCharsets.US_ASCII));
                if (!"HEAD".equalsIgnoreCase(method)) out.write(body);
                out.flush();
            } finally {
                if (conn != null) conn.disconnect();
            }
            return;
        }

        // HLS media segment (.ts / .aac / .m4s): prefetch next 3 segments on-the-fly as playhead moves or seeks!
        List<String> nextSegs = hlsNextSegments.get(remoteUrl);
        if (nextSegs != null) {
            for (final String nextUrl : nextSegs) {
                prefetchPool.submit(() -> fetchOrLoadHlsSegment(nextUrl));
            }
        }
        byte[] seg = fetchOrLoadHlsSegment(remoteUrl);
        if (seg == null) {
            writeSimpleError(out, 502, "Segment fetch failed");
            return;
        }
        String ct = lower.contains(".ts") ? "video/mp2t" : "application/octet-stream";
        String hdr = "HTTP/1.1 200 OK\r\n" +
                     "Content-Type: " + ct + "\r\n" +
                     "Content-Length: " + seg.length + "\r\n" +
                     "Connection: close\r\n\r\n";
        out.write(hdr.getBytes(StandardCharsets.US_ASCII));
        if (!"HEAD".equalsIgnoreCase(method)) out.write(seg);
        out.flush();
    }

    private String rewriteM3u8(URL baseUrl, String raw) {
        StringBuilder sb = new StringBuilder(raw.length() + 512);
        List<String> segmentUrls = new ArrayList<>();
        String[] lines = raw.split("\\r?\\n");
        for (String line : lines) {
            String trimmed = line.trim();
            if (trimmed.isEmpty()) {
                sb.append('\n');
                continue;
            }
            if (trimmed.startsWith("#")) {
                // Rewrite URI="..." attributes inside tags like #EXT-X-MAP or #EXT-X-MEDIA
                if (trimmed.contains("URI=\"")) {
                    sb.append(rewriteUriAttribute(baseUrl, trimmed)).append('\n');
                } else {
                    sb.append(line).append('\n');
                }
            } else {
                try {
                    String resolved = new URL(baseUrl, trimmed).toString();
                    String low = resolved.toLowerCase(Locale.ROOT);
                    boolean childM3u8 = low.contains(".m3u8");
                    if (!childM3u8) {
                        segmentUrls.add(resolved);
                    }
                    String enc = Base64.encodeToString(resolved.getBytes(StandardCharsets.UTF_8),
                                                       Base64.URL_SAFE | Base64.NO_WRAP);
                    String suffix = childM3u8 ? "playlist.m3u8" : (low.contains(".m4s") ? "segment.m4s" : "segment.ts");
                    sb.append("http://127.0.0.1:").append(port).append("/hls/").append(suffix).append("?u=").append(enc).append('\n');
                } catch (Throwable t) {
                    sb.append(line).append('\n');
                }
            }
        }
        // Map each segment -> next 3 segments so continuous playback & seeking both stay prefetched!
        String streamHash = (activeStreamHash != null) ? activeStreamHash : sha1Hex(baseUrl.toString());
        for (int i = 0; i < segmentUrls.size(); i++) {
            hlsSegToStreamHash.put(segmentUrls.get(i), streamHash);
            List<String> ahead = new ArrayList<>(3);
            for (int j = 1; j <= 3 && (i + j) < segmentUrls.size(); j++) {
                ahead.add(segmentUrls.get(i + j));
            }
            if (!ahead.isEmpty()) hlsNextSegments.put(segmentUrls.get(i), ahead);
        }
        // Proactively prefetch first 3 HLS segments so playback begins immediately with zero stall
        for (int i = 0; i < Math.min(3, segmentUrls.size()); i++) {
            final String segUrl = segmentUrls.get(i);
            prefetchPool.submit(() -> fetchOrLoadHlsSegment(segUrl));
        }
        return sb.toString();
    }

    private String rewriteUriAttribute(URL baseUrl, String tagLine) {
        int idx = tagLine.indexOf("URI=\"");
        if (idx < 0) return tagLine;
        int start = idx + 5;
        int end = tagLine.indexOf('"', start);
        if (end <= start) return tagLine;
        String orig = tagLine.substring(start, end);
        try {
            String resolved = new URL(baseUrl, orig).toString();
            String enc = Base64.encodeToString(resolved.getBytes(StandardCharsets.UTF_8),
                                               Base64.URL_SAFE | Base64.NO_WRAP);
            String low = resolved.toLowerCase(Locale.ROOT);
            String suffix = low.contains(".m3u8") ? "playlist.m3u8" : "init.mp4";
            String proxied = "http://127.0.0.1:" + port + "/hls/" + suffix + "?u=" + enc;
            return tagLine.substring(0, start) + proxied + tagLine.substring(end);
        } catch (Throwable t) {
            return tagLine;
        }
    }

    private byte[] fetchOrLoadHlsSegment(String segUrl) {
        String sHash = hlsSegToStreamHash.get(segUrl);
        if (sHash == null) sHash = (activeStreamHash != null) ? activeStreamHash : "default";
        String key = "hls_" + sHash + "_" + sha1Hex(segUrl);
        synchronized (ramWindow) {
            byte[] cached = ramWindow.get(key);
            if (cached != null) return cached;
        }
        Object lock = inFlightLocks.computeIfAbsent(key, k -> new Object());
        synchronized (lock) {
            synchronized (ramWindow) {
                byte[] cached = ramWindow.get(key);
                if (cached != null) return cached;
            }
            File dir = new File(cacheRoot, "hls_" + sHash);
            if (!dir.exists()) dir.mkdirs();
            File f = new File(dir, key + ".seg");
            if (f.exists() && f.length() > 0) {
                byte[] data = readFileBytes(f);
                if (data != null && data.length > 0) {
                    synchronized (ramWindow) { ramWindow.put(key, data); }
                    return data;
                }
            }
            byte[] downloaded = downloadWholeWithRetry(segUrl);
            if (downloaded != null && downloaded.length > 0) {
                writeFileBytesAtomic(f, downloaded);
                synchronized (ramWindow) { ramWindow.put(key, downloaded); }
                trimDiskCacheIfNeeded();
            }
            return downloaded;
        }
    }

    private byte[] downloadRangeWithRetry(String url, long start, long end) {
        for (int attempt = 0; attempt < 3; attempt++) {
            HttpURLConnection conn = null;
            try {
                conn = openConn(url);
                conn.setRequestProperty("Range", "bytes=" + start + "-" + end);
                int code = conn.getResponseCode();
                if (code == 206 || code == 200) {
                    return readAllBytes(conn.getInputStream());
                }
            } catch (Throwable ignored) {
            } finally {
                if (conn != null) conn.disconnect();
            }
        }
        return null;
    }

    private byte[] downloadWholeWithRetry(String url) {
        for (int attempt = 0; attempt < 3; attempt++) {
            HttpURLConnection conn = null;
            try {
                conn = openConn(url);
                if (conn.getResponseCode() < 400) {
                    return readAllBytes(conn.getInputStream());
                }
            } catch (Throwable ignored) {
            } finally {
                if (conn != null) conn.disconnect();
            }
        }
        return null;
    }

    private void proxyDirect(String url, OutputStream out) throws IOException {
        HttpURLConnection conn = openConn(url);
        try {
            int code = conn.getResponseCode();
            String ct = conn.getContentType();
            if (ct == null) ct = "video/mp4";
            String hdr = "HTTP/1.1 " + code + " OK\r\nContent-Type: " + ct + "\r\nConnection: close\r\n\r\n";
            out.write(hdr.getBytes(StandardCharsets.US_ASCII));
            try (InputStream in = conn.getInputStream()) {
                byte[] buf = new byte[64 * 1024];
                int n;
                while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            }
            out.flush();
        } finally {
            conn.disconnect();
        }
    }

    private HttpURLConnection openConn(String urlStr) throws IOException {
        HttpURLConnection conn = (HttpURLConnection) new URL(urlStr).openConnection();
        conn.setInstanceFollowRedirects(true);
        conn.setConnectTimeout(10000);
        conn.setReadTimeout(15000);
        conn.setRequestProperty("User-Agent", "Mozilla/5.0 (Linux; Android 14) Pixel0Video/1.0");
        return conn;
    }

    private static byte[] readAllBytes(InputStream rawIn) throws IOException {
        try (InputStream in = new BufferedInputStream(rawIn, 32 * 1024)) {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[32 * 1024];
            int n;
            while ((n = in.read(buf)) > 0) bos.write(buf, 0, n);
            return bos.toByteArray();
        }
    }

    private static byte[] readFileBytes(File f) {
        try (FileInputStream fis = new FileInputStream(f)) {
            byte[] data = new byte[(int) f.length()];
            int off = 0;
            while (off < data.length) {
                int r = fis.read(data, off, data.length - off);
                if (r <= 0) break;
                off += r;
            }
            return data;
        } catch (Throwable t) {
            return null;
        }
    }

    private static void writeFileBytesAtomic(File dst, byte[] data) {
        File tmp = new File(dst.getParentFile(), dst.getName() + ".tmp");
        try (FileOutputStream fos = new FileOutputStream(tmp)) {
            fos.write(data);
            fos.flush();
        } catch (Throwable t) {
            tmp.delete();
            return;
        }
        if (!tmp.renameTo(dst)) tmp.delete();
    }

    private void trimDiskCacheIfNeeded() {
        if (cacheRoot == null) return;
        List<File> files = new ArrayList<>();
        long total = collectFiles(cacheRoot, files);
        if (total <= MAX_DISK_CACHE_BYTES) return;
        files.sort(Comparator.comparingLong(File::lastModified));
        for (File f : files) {
            if (total <= (MAX_DISK_CACHE_BYTES * 3) / 4) break;
            long len = f.length();
            if (f.delete()) total -= len;
        }
    }

    private static long collectFiles(File dir, List<File> out) {
        long sum = 0;
        File[] list = dir.listFiles();
        if (list == null) return 0;
        for (File f : list) {
            if (f.isDirectory()) sum += collectFiles(f, out);
            else { out.add(f); sum += f.length(); }
        }
        return sum;
    }

    private static void writeSimpleError(OutputStream out, int code, String msg) throws IOException {
        String s = "HTTP/1.1 " + code + " " + msg + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        out.write(s.getBytes(StandardCharsets.US_ASCII));
        out.flush();
    }

    private static String sha1Hex(String s) {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-1");
            byte[] dig = md.digest(s.getBytes(StandardCharsets.UTF_8));
            StringBuilder sb = new StringBuilder(dig.length * 2);
            for (byte b : dig) sb.append(String.format("%02x", b));
            return sb.toString();
        } catch (Throwable t) {
            return Integer.toHexString(s.hashCode());
        }
    }
}

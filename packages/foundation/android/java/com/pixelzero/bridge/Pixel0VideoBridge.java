package com.pixelzero.bridge;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.graphics.ImageFormat;
import android.graphics.SurfaceTexture;
import android.hardware.HardwareBuffer;
import android.media.AudioAttributes;
import android.media.Image;
import android.media.ImageReader;
import android.media.MediaPlayer;
import android.media.PlaybackParams;
import android.net.Uri;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES11Ext;
import android.opengl.GLES20;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.view.Surface;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Pixel0 SDK Android Hardware Video Bridge.
 * Uses Android MediaPlayer (HTTP/HTTPS MP4, HLS .m3u8 live & VOD, local files, assets)
 * + SurfaceTexture + offscreen EGL/GLES2 RGBA8 FBO readback with zero external dependencies.
 */
public final class Pixel0VideoBridge {
    private static final int MAX_CAPTURE_DIM = 720;

    private static HandlerThread sGlThread;
    private static Handler sGlHandler;
    private static MediaPlayer sPlayer;
    private static SurfaceTexture sSurfaceTex;
    private static ImageReader sImageReader;
    private static Surface sSurface;
    private static volatile boolean sUseZeroCopyAhb = (Build.VERSION.SDK_INT >= 29);

    private static EGLDisplay sEglDisplay = EGL14.EGL_NO_DISPLAY;
    private static EGLContext sEglContext = EGL14.EGL_NO_CONTEXT;
    private static EGLSurface sEglSurface = EGL14.EGL_NO_SURFACE;
    private static int sOesTex = 0;
    private static int sFbo = 0;
    private static int sFboTex = 0;
    private static int sProgram = 0;
    private static int sPosLoc = -1;
    private static int sTexLoc = -1;
    private static int sMtxLoc = -1;
    private static int sCapW = 0;
    private static int sCapH = 0;
    private static final ByteBuffer[] sReadBufs = new ByteBuffer[2];
    private static int sReadBufIdx = 0;
    private static final float[] sTexMtx = new float[16];
    private static final FloatBuffer sQuadVerts;

    private static final AtomicBoolean sFramePending = new AtomicBoolean(false);
    private static volatile boolean sPrepared = false;
    private static volatile boolean sBuffering = false;
    private static volatile boolean sLooping = false;
    private static volatile boolean sMuted = false;
    private static volatile float sVolume = 1.0f;
    private static volatile float sRate = 1.0f;
    private static volatile int sVideoW = 0;
    private static volatile int sVideoH = 0;
    private static int sBoundOesW = 0;
    private static int sBoundOesH = 0;
    private static volatile boolean sNeedOesRebind = false;
    private static volatile int sBufferPercent = 0;
    private static volatile long sFpsWindowStartNs = 0;
    private static volatile int sFpsFrameCount = 0;
    private static volatile float sMeasuredFps = 0.0f;
    private static volatile long sSessionGen = 0;
    private static volatile long sSeekEpoch = 0;
    private static volatile boolean sSeeking = false;
    private static volatile String sCurrentUrl = null;

    static {
        // Interleaved X, Y, U, V (V flipped so glReadPixels produces top-down RGBA8 for Vulkan/Metal!)
        float[] quad = new float[] {
            -1f, -1f, 0f, 1f,
             1f, -1f, 1f, 1f,
            -1f,  1f, 0f, 0f,
             1f,  1f, 1f, 0f
        };
        sQuadVerts = ByteBuffer.allocateDirect(quad.length * 4)
            .order(ByteOrder.nativeOrder())
            .asFloatBuffer();
        sQuadVerts.put(quad).position(0);
    }

    public static native void nativeOnVideoFrame(ByteBuffer rgbaDirect, int width, int height);
    public static native void nativeOnHardwareBuffer(HardwareBuffer hb, int width, int height);
    public static native void nativeOnVideoMetrics(
        boolean playing, boolean buffering, boolean isLive,
        float posSec, float durSec, float bufSec,
        int videoW, int videoH, float fps
    );
    public static native void nativeOnVideoError(String message);

    private static synchronized void ensureGlThread() {
        if (sGlThread == null || !sGlThread.isAlive()) {
            sGlThread = new HandlerThread("Pixel0VideoGL");
            sGlThread.start();
            sGlHandler = new Handler(sGlThread.getLooper());
        }
    }

    private static final Runnable sMetricsTick = new Runnable() {
        @Override
        public void run() {
            emitMetrics();
            if (sPlayer != null && sGlHandler != null) {
                sGlHandler.postDelayed(this, 250);
            }
        }
    };

    public static void setZeroCopySupported(boolean supported) {
        sUseZeroCopyAhb = supported && (Build.VERSION.SDK_INT >= 29);
    }

    public static void load(final Context ctx, final String uri, final int sourceKind, final boolean autoplay) {
        if (ctx == null || uri == null || uri.isEmpty()) return;
        ensureGlThread();
        final long gen = ++sSessionGen;
        sGlHandler.post(() -> {
            if (gen != sSessionGen) return;
            releasePlayerOnly();
            sCurrentUrl = (sourceKind == 0) ? uri : null;
            final boolean zeroCopy = sUseZeroCopyAhb && (Build.VERSION.SDK_INT >= 29);
            if (!zeroCopy && !ensureEgl()) {
                safeError("Failed to initialize Android EGL video context");
                return;
            }
            try {
                sPrepared = false;
                sBuffering = true;
                sVideoW = 0;
                sVideoH = 0;
                sBufferPercent = 0;
                sFpsWindowStartNs = System.nanoTime();
                sFpsFrameCount = 0;
                sMeasuredFps = 0.0f;

                if (zeroCopy) {
                    // True zero-copy GPU path (API 29+): MediaPlayer -> ImageReader (ImageFormat.PRIVATE,
                    // USAGE_GPU_SAMPLED_IMAGE) -> AHardwareBuffer -> Vulkan VK_ANDROID_external_memory_android_hardware_buffer.
                    // Zero glReadPixels, zero EGL context, zero CPU copies, full 1080p60 / 4K60 native resolution!
                    sImageReader = ImageReader.newInstance(
                        1, 1, ImageFormat.PRIVATE, 4, HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE);
                    sImageReader.setOnImageAvailableListener(reader -> {
                        Image img = null;
                        HardwareBuffer hb = null;
                        try {
                            img = reader.acquireLatestImage();
                            if (img == null) return;
                            if (gen != sSessionGen || sSeeking || !sPrepared) return;
                            hb = img.getHardwareBuffer();
                            if (hb == null) return;
                            int iw = img.getWidth();
                            int ih = img.getHeight();
                            if (iw <= 0) iw = sVideoW;
                            if (ih <= 0) ih = sVideoH;
                            sFpsFrameCount++;
                            long now = System.nanoTime();
                            long elapsed = now - sFpsWindowStartNs;
                            if (elapsed >= 500_000_000L) {
                                sMeasuredFps = (float) (sFpsFrameCount * 1e9 / (double) elapsed);
                                sFpsFrameCount = 0;
                                sFpsWindowStartNs = now;
                            }
                            nativeOnHardwareBuffer(hb, iw, ih);
                        } catch (Throwable ignored) {
                        } finally {
                            if (hb != null) {
                                try { hb.close(); } catch (Throwable ignored) {}
                            }
                            if (img != null) {
                                try { img.close(); } catch (Throwable ignored) {}
                            }
                        }
                    }, sGlHandler);
                    sSurface = sImageReader.getSurface();
                } else {
                    sSurfaceTex = new SurfaceTexture(sOesTex);
                    sSurfaceTex.setOnFrameAvailableListener(st -> {
                        if (sFramePending.compareAndSet(false, true) && sGlHandler != null) {
                            sGlHandler.post(Pixel0VideoBridge::drainFrame);
                        }
                    }, sGlHandler);
                    sSurface = new Surface(sSurfaceTex);
                }

                final MediaPlayer mp = new MediaPlayer();
                mp.setAudioAttributes(new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                    .build());
                mp.setSurface(sSurface);
                mp.setLooping(sLooping);
                float effVol = sMuted ? 0.0f : sVolume;
                mp.setVolume(effVol, effVol);

                mp.setOnVideoSizeChangedListener((player, width, height) -> {
                    if (gen != sSessionGen) return;
                    if (width > 0 && height > 0) {
                        if (sVideoW != 0 && (width != sVideoW || height != sVideoH)) {
                            // Force fresh GL_TEXTURE_EXTERNAL_OES EGLImage binding on HLS ABR resolution switch
                            // so Android's GLES/Gralloc driver never samples the new NV12/YV12 buffer with the old stride!
                            sNeedOesRebind = true;
                        }
                        sVideoW = width;
                        sVideoH = height;
                        emitMetrics();
                    }
                });

                mp.setOnBufferingUpdateListener((player, percent) -> {
                    if (gen != sSessionGen) return;
                    sBufferPercent = Math.max(0, Math.min(100, percent));
                });

                mp.setOnInfoListener((player, what, extra) -> {
                    if (gen != sSessionGen) return false;
                    if (what == MediaPlayer.MEDIA_INFO_BUFFERING_START) {
                        sBuffering = true;
                        emitMetrics();
                    } else if (what == MediaPlayer.MEDIA_INFO_BUFFERING_END ||
                               what == MediaPlayer.MEDIA_INFO_VIDEO_RENDERING_START) {
                        sBuffering = false;
                        emitMetrics();
                    }
                    return false;
                });

                mp.setOnErrorListener((player, what, extra) -> {
                    if (gen != sSessionGen) return true;
                    sPrepared = false;
                    sBuffering = false;
                    safeError("Playback error (what=" + what + ", extra=" + extra + ")");
                    return true;
                });

                mp.setOnCompletionListener(player -> {
                    if (gen != sSessionGen) return;
                    emitMetrics();
                });

                mp.setOnSeekCompleteListener(player -> {
                    if (gen != sSessionGen) return;
                    sSeeking = false;
                    sBuffering = false;
                    // Rebind OES texture after seek so post-flush YUV buffers always get a fresh EGLImage descriptor
                    sNeedOesRebind = true;
                    // Re-apply playback speed after seek (Android NuPlayer HLS resets rate to 1.0x on seek!)
                    applyPlaybackRateLocked(player, player.isPlaying());
                    emitMetrics();
                });

                mp.setOnPreparedListener(player -> {
                    if (gen != sSessionGen) return;
                    sPrepared = true;
                    sBuffering = false;
                    sVideoW = player.getVideoWidth();
                    sVideoH = player.getVideoHeight();
                    if (autoplay) {
                        player.start();
                    }
                    applyPlaybackRateLocked(player, autoplay);
                    emitMetrics();
                    sGlHandler.removeCallbacks(sMetricsTick);
                    sGlHandler.postDelayed(sMetricsTick, 250);
                });

                if (sourceKind == 2) {
                    // Asset
                    String assetName = uri.startsWith("assets/") ? uri.substring(7) : uri;
                    AssetFileDescriptor afd = ctx.getAssets().openFd(assetName);
                    mp.setDataSource(afd.getFileDescriptor(), afd.getStartOffset(), afd.getLength());
                    afd.close();
                } else if (sourceKind == 1) {
                    // Local file
                    mp.setDataSource(uri);
                } else {
                    // Network HTTP/HTTPS/HLS: route through Pixel0's sliding-window RAM (~8 MB) + 150 MB disk cache proxy
                    String proxied = Pixel0StreamCache.get().proxyUrl(ctx, uri);
                    Map<String, String> headers = new HashMap<>();
                    headers.put("User-Agent", "Mozilla/5.0 (Linux; Android 14) Pixel0Video/1.0");
                    mp.setDataSource(ctx, Uri.parse(proxied), headers);
                }
                sPlayer = mp;
                emitMetrics();
                mp.prepareAsync();
            } catch (Throwable t) {
                safeError("Video load failed: " + t.getMessage());
            }
        });
    }

    private static void applyPlaybackRateLocked(MediaPlayer player, boolean shouldPlay) {
        if (player == null || !sPrepared || Build.VERSION.SDK_INT < 23) return;
        try {
            PlaybackParams pp = new PlaybackParams();
            pp.setSpeed(sRate);
            pp.setPitch(1.0f);
            pp.setAudioFallbackMode(PlaybackParams.AUDIO_FALLBACK_MODE_DEFAULT);
            player.setPlaybackParams(pp);
            if (!shouldPlay && player.isPlaying()) {
                player.pause();
            }
        } catch (Throwable ignored) {
            try {
                // Secondary fallback without explicit pitch/fallback mode for strict HLS codecs
                PlaybackParams pp2 = new PlaybackParams().setSpeed(sRate);
                player.setPlaybackParams(pp2);
                if (!shouldPlay && player.isPlaying()) player.pause();
            } catch (Throwable ignored2) {}
        }
    }

    public static void setPlaying(final boolean playing) {
        ensureGlThread();
        sGlHandler.post(() -> {
            if (sPlayer == null || !sPrepared) return;
            try {
                if (playing) {
                    if (!sPlayer.isPlaying()) sPlayer.start();
                    if (Math.abs(sRate - 1.0f) > 0.01f) applyPlaybackRateLocked(sPlayer, true);
                } else {
                    if (sPlayer.isPlaying()) sPlayer.pause();
                }
                emitMetrics();
            } catch (Throwable ignored) {}
        });
    }

    public static void seek(final float posSec) {
        ensureGlThread();
        final long epoch = ++sSeekEpoch;
        sSeeking = true;
        sGlHandler.post(() -> {
            if (sPlayer == null || !sPrepared || epoch != sSeekEpoch) return;
            try {
                sBuffering = true;
                int ms = Math.max(0, Math.round(posSec * 1000.0f));
                if (Build.VERSION.SDK_INT >= 26) {
                    // SEEK_PREVIOUS_SYNC lands cleanly on an IDR keyframe (prevents P/B-frame green corruption on HLS/H.264)
                    sPlayer.seekTo(ms, MediaPlayer.SEEK_PREVIOUS_SYNC);
                } else {
                    sPlayer.seekTo(ms);
                }
                emitMetrics();
            } catch (Throwable ignored) {
                sSeeking = false;
            }
        });
    }

    public static void setVolume(final float vol) {
        sVolume = Math.max(0.0f, Math.min(1.0f, vol));
        ensureGlThread();
        sGlHandler.post(() -> {
            if (sPlayer == null) return;
            try {
                float eff = sMuted ? 0.0f : sVolume;
                sPlayer.setVolume(eff, eff);
            } catch (Throwable ignored) {}
        });
    }

    public static void setMuted(final boolean muted) {
        sMuted = muted;
        ensureGlThread();
        sGlHandler.post(() -> {
            if (sPlayer == null) return;
            try {
                float eff = sMuted ? 0.0f : sVolume;
                sPlayer.setVolume(eff, eff);
            } catch (Throwable ignored) {}
        });
    }

    public static void setLooping(final boolean looping) {
        sLooping = looping;
        ensureGlThread();
        sGlHandler.post(() -> {
            if (sPlayer == null) return;
            try { sPlayer.setLooping(looping); } catch (Throwable ignored) {}
        });
    }

    public static void setPlaybackRate(final float rate) {
        sRate = Math.max(0.25f, Math.min(3.0f, rate));
        ensureGlThread();
        sGlHandler.post(() -> {
            if (sPlayer == null || !sPrepared) return;
            applyPlaybackRateLocked(sPlayer, sPlayer.isPlaying());
            emitMetrics();
        });
    }

    public static void stop() {
        ++sSessionGen;
        if (sGlHandler != null) {
            sGlHandler.post(Pixel0VideoBridge::releasePlayerOnly);
        }
    }

    public static void dispose() {
        ++sSessionGen;
        final String urlToClean = sCurrentUrl;
        sCurrentUrl = null;
        if (urlToClean != null) {
            Pixel0StreamCache.get().clearCacheForUrl(urlToClean);
        }
        if (sGlHandler != null) {
            sGlHandler.post(() -> {
                releasePlayerOnly();
                sReadBufs[0] = null;
                sReadBufs[1] = null;
                if (sFbo != 0) {
                    int[] f = new int[] { sFbo };
                    GLES20.glDeleteFramebuffers(1, f, 0);
                    sFbo = 0;
                }
                if (sFboTex != 0) {
                    int[] t = new int[] { sFboTex };
                    GLES20.glDeleteTextures(1, t, 0);
                    sFboTex = 0;
                }
                sCapW = 0;
                sCapH = 0;
            });
        }
    }

    private static void releasePlayerOnly() {
        if (sGlHandler != null) sGlHandler.removeCallbacks(sMetricsTick);
        sPrepared = false;
        sBuffering = false;
        sSeeking = false;
        sBoundOesW = 0;
        sBoundOesH = 0;
        sNeedOesRebind = false;
        if (sPlayer != null) {
            try { sPlayer.stop(); } catch (Throwable ignored) {}
            try { sPlayer.release(); } catch (Throwable ignored) {}
            sPlayer = null;
        }
        if (sSurface != null) {
            try { sSurface.release(); } catch (Throwable ignored) {}
            sSurface = null;
        }
        if (sSurfaceTex != null) {
            try { sSurfaceTex.release(); } catch (Throwable ignored) {}
            sSurfaceTex = null;
        }
        if (sImageReader != null) {
            try { sImageReader.close(); } catch (Throwable ignored) {}
            sImageReader = null;
        }
        sFramePending.set(false);
    }

    private static void emitMetrics() {
        try {
            boolean playing = false;
            float posSec = 0.0f;
            float durSec = 0.0f;
            float bufSec = 0.0f;
            boolean isLive = false;
            if (sPlayer != null && sPrepared) {
                playing = sPlayer.isPlaying();
                int p = sPlayer.getCurrentPosition();
                int d = sPlayer.getDuration();
                posSec = Math.max(0.0f, p / 1000.0f);
                if (d > 0) {
                    durSec = d / 1000.0f;
                    bufSec = durSec * (sBufferPercent / 100.0f);
                } else {
                    isLive = true;
                }
            }
            nativeOnVideoMetrics(playing, sBuffering, isLive, posSec, durSec, bufSec, sVideoW, sVideoH, sMeasuredFps);
        } catch (Throwable ignored) {}
    }

    private static void safeError(String msg) {
        try { nativeOnVideoError(msg != null ? msg : "Video error"); } catch (Throwable ignored) {}
    }

    private static void rebindOesTextureLocked() {
        if (sSurfaceTex == null || sEglDisplay == EGL14.EGL_NO_DISPLAY) return;
        try {
            sSurfaceTex.detachFromGLContext();
            if (sOesTex != 0) {
                int[] del = new int[] { sOesTex };
                GLES20.glDeleteTextures(1, del, 0);
                sOesTex = 0;
            }
            int[] tex = new int[1];
            GLES20.glGenTextures(1, tex, 0);
            sOesTex = tex[0];
            GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, sOesTex);
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR);
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR);
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE);
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE);
            sSurfaceTex.attachToGLContext(sOesTex);
            sBoundOesW = sVideoW;
            sBoundOesH = sVideoH;
        } catch (Throwable ignored) {}
    }

    private static void drainFrame() {
        sFramePending.set(false);
        if (sSurfaceTex == null || sEglDisplay == EGL14.EGL_NO_DISPLAY) return;
        try {
            if (sNeedOesRebind || (sVideoW > 0 && sBoundOesW > 0 && (sVideoW != sBoundOesW || sVideoH != sBoundOesH))) {
                sNeedOesRebind = false;
                rebindOesTextureLocked();
            } else if (sBoundOesW == 0 && sVideoW > 0) {
                sBoundOesW = sVideoW;
                sBoundOesH = sVideoH;
            }
            sSurfaceTex.updateTexImage();
            // Always drain SurfaceTexture buffer to prevent decoder stall, but discard stale pre-seek frames
            if (sSeeking || !sPrepared) return;
            sSurfaceTex.getTransformMatrix(sTexMtx);

            int vw = sVideoW > 0 ? sVideoW : 640;
            int vh = sVideoH > 0 ? sVideoH : 360;
            int tw = vw;
            int th = vh;
            int maxSide = Math.max(vw, vh);
            if (maxSide > MAX_CAPTURE_DIM) {
                float scale = (float) MAX_CAPTURE_DIM / (float) maxSide;
                tw = Math.max(8, (Math.round(vw * scale) & ~7));
                th = Math.max(8, (Math.round(vh * scale) & ~7));
            } else {
                tw = Math.max(8, (tw & ~7));
                th = Math.max(8, (th & ~7));
            }
            ensureFbo(tw, th);
            ByteBuffer rb = sReadBufs[sReadBufIdx];
            if (sFbo == 0 || rb == null) return;

            GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, sFbo);
            GLES20.glViewport(0, 0, sCapW, sCapH);
            GLES20.glPixelStorei(GLES20.GL_PACK_ALIGNMENT, 1);
            GLES20.glUseProgram(sProgram);
            GLES20.glActiveTexture(GLES20.GL_TEXTURE0);
            GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, sOesTex);
            GLES20.glUniformMatrix4fv(sMtxLoc, 1, false, sTexMtx, 0);

            sQuadVerts.position(0);
            GLES20.glEnableVertexAttribArray(sPosLoc);
            GLES20.glVertexAttribPointer(sPosLoc, 2, GLES20.GL_FLOAT, false, 16, sQuadVerts);
            sQuadVerts.position(2);
            GLES20.glEnableVertexAttribArray(sTexLoc);
            GLES20.glVertexAttribPointer(sTexLoc, 2, GLES20.GL_FLOAT, false, 16, sQuadVerts);

            GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4);

            rb.rewind();
            GLES20.glReadPixels(0, 0, sCapW, sCapH, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, rb);
            GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, 0);

            sFpsFrameCount++;
            long now = System.nanoTime();
            long elapsed = now - sFpsWindowStartNs;
            if (elapsed >= 500_000_000L) {
                sMeasuredFps = (float) (sFpsFrameCount * 1e9 / (double) elapsed);
                sFpsFrameCount = 0;
                sFpsWindowStartNs = now;
            }

            sReadBufIdx = 1 - sReadBufIdx;
            nativeOnVideoFrame(rb, sCapW, sCapH);
        } catch (Throwable ignored) {}
    }

    private static boolean ensureEgl() {
        if (sEglContext != EGL14.EGL_NO_CONTEXT) {
            EGL14.eglMakeCurrent(sEglDisplay, sEglSurface, sEglSurface, sEglContext);
            return true;
        }
        sEglDisplay = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        if (sEglDisplay == EGL14.EGL_NO_DISPLAY) return false;
        int[] ver = new int[2];
        if (!EGL14.eglInitialize(sEglDisplay, ver, 0, ver, 1)) return false;

        int[] cfgAttr = new int[] {
            EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
            EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
            EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8,
            EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_ALPHA_SIZE, 8,
            EGL14.EGL_NONE
        };
        EGLConfig[] cfgs = new EGLConfig[1];
        int[] ncfg = new int[1];
        if (!EGL14.eglChooseConfig(sEglDisplay, cfgAttr, 0, cfgs, 0, 1, ncfg, 0) || ncfg[0] == 0) return false;

        int[] ctxAttr = new int[] { EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE };
        sEglContext = EGL14.eglCreateContext(sEglDisplay, cfgs[0], EGL14.EGL_NO_CONTEXT, ctxAttr, 0);
        if (sEglContext == EGL14.EGL_NO_CONTEXT) return false;

        int[] pbAttr = new int[] { EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE };
        sEglSurface = EGL14.eglCreatePbufferSurface(sEglDisplay, cfgs[0], pbAttr, 0);
        if (sEglSurface == EGL14.EGL_NO_SURFACE) return false;
        if (!EGL14.eglMakeCurrent(sEglDisplay, sEglSurface, sEglSurface, sEglContext)) return false;

        int[] tex = new int[1];
        GLES20.glGenTextures(1, tex, 0);
        sOesTex = tex[0];
        GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, sOesTex);
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR);
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR);
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE);
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE);

        String vs =
            "attribute vec2 aPos;\n" +
            "attribute vec2 aTex;\n" +
            "uniform mat4 uMtx;\n" +
            "varying vec2 vTex;\n" +
            "void main() {\n" +
            "  gl_Position = vec4(aPos, 0.0, 1.0);\n" +
            "  vTex = (uMtx * vec4(aTex, 0.0, 1.0)).xy;\n" +
            "}\n";
        String fs =
            "#extension GL_OES_EGL_image_external : require\n" +
            "precision mediump float;\n" +
            "uniform samplerExternalOES uTex;\n" +
            "varying vec2 vTex;\n" +
            "void main() {\n" +
            "  gl_FragColor = vec4(texture2D(uTex, vTex).rgb, 1.0);\n" +
            "}\n";
        int vsh = compileShader(GLES20.GL_VERTEX_SHADER, vs);
        int fsh = compileShader(GLES20.GL_FRAGMENT_SHADER, fs);
        sProgram = GLES20.glCreateProgram();
        GLES20.glAttachShader(sProgram, vsh);
        GLES20.glAttachShader(sProgram, fsh);
        GLES20.glLinkProgram(sProgram);
        sPosLoc = GLES20.glGetAttribLocation(sProgram, "aPos");
        sTexLoc = GLES20.glGetAttribLocation(sProgram, "aTex");
        sMtxLoc = GLES20.glGetUniformLocation(sProgram, "uMtx");
        return true;
    }

    private static int compileShader(int type, String src) {
        int s = GLES20.glCreateShader(type);
        GLES20.glShaderSource(s, src);
        GLES20.glCompileShader(s);
        return s;
    }

    private static void ensureFbo(int w, int h) {
        if (sFbo != 0 && sCapW == w && sCapH == h && sReadBufs[0] != null) return;
        if (sFbo != 0) {
            int[] f = new int[] { sFbo };
            GLES20.glDeleteFramebuffers(1, f, 0);
            sFbo = 0;
        }
        if (sFboTex != 0) {
            int[] t = new int[] { sFboTex };
            GLES20.glDeleteTextures(1, t, 0);
            sFboTex = 0;
        }
        int[] tex = new int[1];
        GLES20.glGenTextures(1, tex, 0);
        sFboTex = tex[0];
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, sFboTex);
        GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_RGBA, w, h, 0,
                            GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, null);
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR);
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR);

        int[] fb = new int[1];
        GLES20.glGenFramebuffers(1, fb, 0);
        sFbo = fb[0];
        GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, sFbo);
        GLES20.glFramebufferTexture2D(GLES20.GL_FRAMEBUFFER, GLES20.GL_COLOR_ATTACHMENT0,
                                      GLES20.GL_TEXTURE_2D, sFboTex, 0);
        GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER, 0);

        sCapW = w;
        sCapH = h;
        sReadBufs[0] = ByteBuffer.allocateDirect(w * h * 4).order(ByteOrder.nativeOrder());
        sReadBufs[1] = ByteBuffer.allocateDirect(w * h * 4).order(ByteOrder.nativeOrder());
    }
}

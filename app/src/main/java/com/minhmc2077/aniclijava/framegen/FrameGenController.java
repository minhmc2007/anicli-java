package com.minhmc2077.aniclijava.framegen;

import android.graphics.ImageFormat;
import android.hardware.HardwareBuffer;
import android.media.Image;
import android.media.ImageReader;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Choreographer;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * Thin ImageReader + Choreographer + JNI wrapper around the native C++/Vulkan
 * anime frame interpolation engine.
 */
public final class FrameGenController
        implements ImageReader.OnImageAvailableListener, Choreographer.FrameCallback,
        SurfaceHolder.Callback {
    public interface Listener {
        void onInputSurface(@NonNull Surface surface);

        void onFailure(@NonNull String reason);

        void onBypass(@NonNull String reason);
    }

    private final SurfaceView view;
    private final SurfaceHolder holder;
    private final Listener listener;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private Choreographer choreographer;

    private long nativeHandle = 0L;
    private ImageReader reader;
    private int targetFps = 60;
    private int videoWidth = 0;
    private int videoHeight = 0;
    private int surfaceWidth = 0;
    private int surfaceHeight = 0;
    private int rotationDegrees = 0;
    private boolean started = false;
    private boolean released = false;
    private boolean paused = false;
    private boolean reported = false;
    private boolean surfaceReady = false;
    private boolean frameCallbackPosted = false;

    private volatile long lastMetaPtsUs = Long.MIN_VALUE;
    private volatile long lastMetaReleaseNs = 0L;
    private int inputLogCount = 0;

    public FrameGenController(SurfaceView view, Listener listener) {
        this.view = view;
        this.holder = view.getHolder();
        this.listener = listener;
    }

    public void start() {
        runOnMain(() -> {
            if (started || released) {
                return;
            }
            started = true;
            holder.addCallback(this);
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.P) {
                reportBypass("frame generation requires Android 9+");
                return;
            }
            Surface surface = holder.getSurface();
            if (surface != null && surface.isValid()) {
                surfaceReady = true;
                initializeSession();
            }
        });
    }

    public void setTargetFps(int fps) {
        runOnMain(() -> {
            targetFps = fps >= 120 ? 120 : 60;
            if (nativeHandle != 0L) {
                FrameGenNative.nativeSetTargetFps(nativeHandle, targetFps);
            }
        });
    }

    public void setVideoSize(int width, int height) {
        setVideoSize(width, height, 0);
    }

    public void setVideoSize(int width, int height, int rotation) {
        runOnMain(() -> {
            if (width <= 0 || height <= 0 || released) {
                return;
            }
            int normalizedRotation = ((rotation % 360) + 360) % 360;
            if (width == videoWidth && height == videoHeight
                    && normalizedRotation == rotationDegrees) {
                return;
            }
            videoWidth = width;
            videoHeight = height;
            rotationDegrees = normalizedRotation;
            Log.i("FrameGen", "video size " + videoWidth + "x" + videoHeight
                    + " rotation=" + rotationDegrees);
            if (nativeHandle == 0L) {
                return;
            }
            int status = FrameGenNative.nativeSetGeometry(
                    nativeHandle, videoWidth, videoHeight, rotationDegrees);
            if (status != 0) {
                reportFailure("geometry update failed: " + status);
            }
        });
    }

    public void setPaused(boolean shouldPause) {
        runOnMain(() -> {
            if (released) {
                return;
            }
            paused = shouldPause;
            if (nativeHandle != 0L) {
                FrameGenNative.nativeSetPaused(nativeHandle, paused);
            }
            if (paused) {
                removeFrameCallback();
            } else if (nativeHandle != 0L) {
                scheduleFrameCallback();
            }
        });
    }

    public void release() {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            releaseInternal();
            return;
        }
        CountDownLatch latch = new CountDownLatch(1);
        mainHandler.post(() -> {
            releaseInternal();
            latch.countDown();
        });
        try {
            latch.await(2, TimeUnit.SECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    /** Optional timing metadata from ExoPlayer's VideoFrameMetadataListener. */
    public void onFrameTiming(long presentationTimeUs, long releaseTimeNs) {
        lastMetaPtsUs = presentationTimeUs;
        lastMetaReleaseNs = releaseTimeNs;
    }

    private void runOnMain(Runnable runnable) {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            runnable.run();
        } else {
            mainHandler.post(runnable);
        }
    }

    private void initializeSession() {
        if (released || nativeHandle != 0L || !surfaceReady) {
            return;
        }
        Surface outputSurface = holder.getSurface();
        if (outputSurface == null || !outputSurface.isValid()) {
            return;
        }
        int width = videoWidth > 0 ? videoWidth : fallbackWidth();
        int height = videoHeight > 0 ? videoHeight : fallbackHeight();
        int outputWidth = surfaceWidth > 0 ? surfaceWidth : fallbackWidth();
        int outputHeight = surfaceHeight > 0 ? surfaceHeight : fallbackHeight();
        long handle = FrameGenNative.nativeCreate(
                outputSurface, outputWidth, outputHeight, targetFps);
        if (handle == 0L) {
            reportFailure("Vulkan frame generation initialization failed");
            return;
        }
        nativeHandle = handle;
        if (videoWidth > 0 && videoHeight > 0) {
            int status = FrameGenNative.nativeSetGeometry(
                    nativeHandle, videoWidth, videoHeight, rotationDegrees);
            if (status != 0) {
                reportFailure("geometry setup failed: " + status);
                return;
            }
        }
        if (!createReader(width, height)) {
            reportBypass("unsupported decoder input surface");
            return;
        }
        if (paused) {
            FrameGenNative.nativeSetPaused(nativeHandle, true);
        } else {
            scheduleFrameCallback();
        }
    }

    private int fallbackWidth() {
        int w = view.getWidth();
        return w > 0 ? w : 1920;
    }

    private int fallbackHeight() {
        int h = view.getHeight();
        return h > 0 ? h : 1080;
    }

    @SuppressWarnings("deprecation")
    private boolean createReader(int width, int height) {
        try {
            ImageReader newReader;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                long usage = HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE
                        | HardwareBuffer.USAGE_GPU_COLOR_OUTPUT;
                newReader = ImageReader.newInstance(
                        width, height, ImageFormat.PRIVATE, 6, usage);
            } else {
                newReader = ImageReader.newInstance(
                        width, height, ImageFormat.PRIVATE, 6);
            }
            newReader.setOnImageAvailableListener(this, mainHandler);
            reader = newReader;
            listener.onInputSurface(newReader.getSurface());
            return true;
        } catch (Throwable t) {
            reportBypass("ImageReader PRIVATE surface unavailable: " + t.getMessage());
            return false;
        }
    }

    private void closeReader() {
        if (reader != null) {
            reader.setOnImageAvailableListener(null, null);
            reader.close();
            reader = null;
        }
    }

    private void scheduleFrameCallback() {
        if (frameCallbackPosted || released || paused || nativeHandle == 0L) {
            return;
        }
        if (choreographer == null) {
            choreographer = Choreographer.getInstance();
        }
        choreographer.postFrameCallback(this);
        frameCallbackPosted = true;
    }

    private void removeFrameCallback() {
        if (choreographer != null && frameCallbackPosted) {
            choreographer.removeFrameCallback(this);
        }
        frameCallbackPosted = false;
    }

    @Override
    public void doFrame(long frameTimeNanos) {
        frameCallbackPosted = false;
        if (released || paused || nativeHandle == 0L) {
            return;
        }
        int status = FrameGenNative.nativeRender(nativeHandle, frameTimeNanos);
        if (status != 0) {
            reportFailure("render failed: " + status);
            return;
        }
        scheduleFrameCallback();
    }

    @Override
    public void onImageAvailable(ImageReader imageReader) {
        if (released || nativeHandle == 0L) {
            drainAndClose(imageReader);
            return;
        }
        Image image = null;
        HardwareBuffer buffer = null;
        try {
            while ((image = imageReader.acquireNextImage()) != null) {
                long rawPts = image.getTimestamp();
                long ptsNs = rawPts;
                long now = System.nanoTime();
                if (ptsNs <= 0) {
                    ptsNs = now;
                }
                long releaseNs = now;
                long metaPts = lastMetaPtsUs;
                long metaRelease = lastMetaReleaseNs;
                if (metaRelease > 0 && metaPts != Long.MIN_VALUE
                        && Math.abs(ptsNs / 1000L - metaPts) <= 2000L) {
                    releaseNs = metaRelease;
                }
                buffer = image.getHardwareBuffer();
                if (buffer == null) {
                    image.close();
                    image = null;
                    continue;
                }
                int status = FrameGenNative.nativeSubmitFrame(
                        nativeHandle, buffer, ptsNs, releaseNs);
                if (inputLogCount < 24) {
                    inputLogCount++;
                    Log.d("FrameGen", "frame rawPts=" + rawPts + " pts=" + ptsNs
                            + " metaPtsUs=" + metaPts + " releaseNs=" + releaseNs
                            + " status=" + status);
                }
                buffer.close();
                buffer = null;
                image.close();
                image = null;
                if (status == 1) {
                    reportBypass("non-24 fps source");
                    return;
                } else if (status == 2) {
                    reportBypass("unsupported input buffer");
                    return;
                }
            }
        } catch (Throwable t) {
            if (buffer != null) {
                try {
                    buffer.close();
                } catch (Throwable ignored) {
                    // Already closed.
                }
            }
            if (image != null) {
                try {
                    image.close();
                } catch (Throwable ignored) {
                    // Already closed.
                }
            }
            reportFailure("frame input error: " + t.getMessage());
        }
    }

    private void drainAndClose(ImageReader imageReader) {
        try {
            Image image;
            while ((image = imageReader.acquireNextImage()) != null) {
                image.close();
            }
        } catch (Throwable ignored) {
            // Reader may already be closed.
        }
    }

    private void releaseNative() {
        removeFrameCallback();
        closeReader();
        if (nativeHandle != 0L) {
            FrameGenNative.nativeRelease(nativeHandle);
            nativeHandle = 0L;
        }
    }

    private void releaseInternal() {
        if (released) {
            return;
        }
        released = true;
        stopped = true;
        releaseNative();
        holder.removeCallback(this);
        mainHandler.removeCallbacksAndMessages(null);
    }

    private boolean stopped = false;

    @Override
    public void surfaceCreated(@NonNull SurfaceHolder surfaceHolder) {
        surfaceReady = true;
        if (started && !released && !stopped) {
            initializeSession();
        }
    }

    @Override
    public void surfaceChanged(@NonNull SurfaceHolder surfaceHolder, int format, int width,
                               int height) {
        if (width <= 0 || height <= 0) {
            return;
        }
        surfaceWidth = width;
        surfaceHeight = height;
        if (nativeHandle != 0L) {
            int status = FrameGenNative.nativeSetSurfaceSize(nativeHandle, width, height);
            if (status != 0) {
                reportFailure("surface size update failed: " + status);
            }
        }
    }

    @Override
    public void surfaceDestroyed(@NonNull SurfaceHolder surfaceHolder) {
        surfaceReady = false;
        releaseNative();
    }

    private void reportFailure(String reason) {
        reportOnce(false, reason);
    }

    private void reportBypass(String reason) {
        reportOnce(true, reason);
    }

    private void reportOnce(boolean bypass, String reason) {
        mainHandler.post(() -> {
            if (reported || released) {
                return;
            }
            reported = true;
            releaseNative();
            if (bypass) {
                listener.onBypass(reason);
            } else {
                listener.onFailure(reason);
            }
        });
    }
}

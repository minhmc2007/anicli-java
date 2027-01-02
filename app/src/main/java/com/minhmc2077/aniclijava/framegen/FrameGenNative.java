package com.minhmc2077.aniclijava.framegen;

import android.hardware.HardwareBuffer;
import android.view.Surface;

/** Thin JNI surface for the native Vulkan frame interpolation engine. */
public final class FrameGenNative {
    public static final int STATUS_OK = 0;
    public static final int STATUS_BYPASS_NON_24 = 1;
    public static final int STATUS_UNSUPPORTED = 2;
    public static final int STATUS_DROPPED = 3;

    static {
        System.loadLibrary("anicli_fg");
    }

    private FrameGenNative() {}

    public static native long nativeCreate(Surface outputSurface, int width, int height, int targetFps);

    public static native int nativeSetTargetFps(long handle, int targetFps);

    public static native int nativeSetGeometry(long handle, int width, int height, int rotationDegrees);

    public static native int nativeSetSurfaceSize(long handle, int width, int height);

    public static native int nativeSubmitFrame(
            long handle, HardwareBuffer buffer, long presentationTimeNs, long releaseTimeNs);

    public static native int nativeRender(long handle, long frameTimeNanos);

    public static native void nativeSetPaused(long handle, boolean paused);

    public static native void nativeRelease(long handle);

    public static native String nativeGetCapabilities();
}

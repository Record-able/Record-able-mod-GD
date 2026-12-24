package com.capablecreations.gdrtest;

import android.content.Context;
import android.opengl.GLSurfaceView;
import javax.microedition.khronos.egl.EGL10;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.egl.EGLDisplay;
import javax.microedition.khronos.opengles.GL10;

/** A GLSurfaceView that is set up, paused and resumed as the Geode launcher 1.9.1 does it with the game's. */
final class GameView extends GLSurfaceView implements GLSurfaceView.Renderer {
    /** The size stays that of the window when width is 0. More than 0 samples: with multisampling. */
    GameView(Context context, int width, int height, int samples) {
        super(context);
        setEGLContextClientVersion(2);
        setEGLConfigChooser(new LauncherConfigs(samples));
        setPreserveEGLContextOnPause(true);
        if (width > 0) getHolder().setFixedSize(width, height);
        setRenderer(this);
    }

    @Override
    public void onPause() {
        queueEvent(Native::pause);
        setRenderMode(RENDERMODE_WHEN_DIRTY);
        super.onPause();
    }

    @Override
    public void onResume() {
        super.onResume();
        setRenderMode(RENDERMODE_CONTINUOUSLY);
        queueEvent(Native::resume);
    }

    /** What the system may do to an app in the background. */
    void loseContext() {
        setPreserveEGLContextOnPause(false);
        onPause();
        setPreserveEGLContextOnPause(true);
        onResume();
    }

    @Override
    public void onSurfaceCreated(GL10 gl, EGLConfig config) {
        Native.newContext();
    }

    @Override
    public void onSurfaceChanged(GL10 gl, int width, int height) {
        Native.resized(width, height);
    }

    @Override
    public void onDrawFrame(GL10 gl) {
        Native.frame();
    }

    /** The launcher's order: RGBA 8888, RGB 888, RGB 565, each with depth 16 and stencil 8, then anything. */
    private static final class LauncherConfigs implements GLSurfaceView.EGLConfigChooser {
        private static final int[][] WANTED = {{8, 8, 8, 8, 16, 8}, {8, 8, 8, 0, 16, 8}, {5, 6, 5, 0, 16, 8}, {0, 0, 0, 0, 0, 0}};
        private final int samples;

        LauncherConfigs(int samples) {
            this.samples = samples;
        }

        @Override
        public EGLConfig chooseConfig(EGL10 egl, EGLDisplay display) {
            EGLConfig config = choose(egl, display, samples);
            if (config == null && samples > 0) {
                Native.skip("no EGL config with " + samples + " samples");
                config = choose(egl, display, 0);
            }
            if (config == null) throw new IllegalStateException("no EGL config");
            return config;
        }

        private static EGLConfig choose(EGL10 egl, EGLDisplay display, int samples) {
            for (int[] w : WANTED) {
                int[] attributes = {
                    EGL10.EGL_RENDERABLE_TYPE, 4,
                    EGL10.EGL_RED_SIZE, w[0], EGL10.EGL_GREEN_SIZE, w[1], EGL10.EGL_BLUE_SIZE, w[2], EGL10.EGL_ALPHA_SIZE, w[3],
                    EGL10.EGL_DEPTH_SIZE, w[4], EGL10.EGL_STENCIL_SIZE, w[5],
                    EGL10.EGL_SAMPLE_BUFFERS, samples > 0 ? 1 : 0, EGL10.EGL_SAMPLES, samples, EGL10.EGL_NONE};
                EGLConfig[] found = new EGLConfig[1];
                int[] count = new int[1];
                if (egl.eglChooseConfig(display, attributes, found, 1, count) && count[0] > 0) return found[0];
            }
            return null;
        }
    }
}

package com.capablecreations.gdrtest;

/** The native half, see testapp/native/runner.hpp. */
final class Native {
    static {
        System.loadLibrary("gdrtest");
    }

    private Native() {}

    /** Before all others. */
    static native void open(String sharedFolder, String internalFolder);

    static native void command(String run, String plan, String switches);

    static native void skip(String why);

    static native void focus(boolean has);

    // On the GL thread, as the game's own native calls.

    static native void newContext();

    static native void resized(int width, int height);

    static native void frame();

    static native void pause();

    static native void resume();

    /** On the main thread, again and again while the GL thread is paused. */
    static native void away();
}

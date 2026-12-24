package org.fmod;

import android.content.Context;

/** Stand-in for the launcher's class of this name: the recorder's second way to a Context. The field is private there too. */
public final class FMOD {
    private static Context gContext;

    private FMOD() {}

    public static void init(Context context) {
        gContext = context;
    }
}

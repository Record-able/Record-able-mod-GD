package com.customRobTop;

import android.app.Activity;
import java.lang.ref.WeakReference;

/** Stand-in for the launcher's class of this name: the recorder's first way to a Context. */
public final class BaseRobTopActivity {
    public static WeakReference<Activity> me;

    private BaseRobTopActivity() {}
}

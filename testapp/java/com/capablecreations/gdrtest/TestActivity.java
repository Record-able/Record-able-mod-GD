package com.capablecreations.gdrtest;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.WindowManager;
import com.customRobTop.BaseRobTopActivity;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.ref.WeakReference;
import org.fmod.FMOD;

/**
 * Plays the part of the launcher's GeometryDashActivity, with its order of focus, resume and pause.
 * Extras: run (a name for the results), plan (see plan.hpp), switches (the same), width, height, samples.
 */
public final class TestActivity extends Activity {
    private static final long AWAY_EVERY_MS = 50;

    private static TestActivity activity;

    private final Handler main = new Handler(Looper.getMainLooper());
    private final Runnable away = this::goOnAway;
    private GameView view;
    private boolean running;
    private boolean paused;
    private boolean focus;

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        activity = this;
        openWay("");
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        File shared = getExternalMediaDirs()[0];
        try {
            new File(shared, ".nomedia").createNewFile();  // Geode has one there too
            unpack("sample.mp4", new File(shared, "sample.mp4"));
        } catch (IOException e) {
            throw new IllegalStateException(e);
        }
        Native.open(shared.getAbsolutePath(), getFilesDir().getAbsolutePath());
        Intent intent = getIntent();
        view = new GameView(this, intent.getIntExtra("width", 960), intent.getIntExtra("height", 540), intent.getIntExtra("samples", 0));
        setContentView(view);
        // Android makes the activity anew when something like the font weight changes, soon after the start of the phone too. The plan
        // from this intent has then begun already.
        if (saved == null) onNewIntent(intent);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        main.removeCallbacks(away);  // another activity in this process may draw already
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        String plan = intent.getStringExtra("plan");
        String switches = intent.getStringExtra("switches");
        if (plan != null) Native.command(intent.getStringExtra("run"), plan, switches == null ? "" : switches);
    }

    @Override
    public void onWindowFocusChanged(boolean has) {
        super.onWindowFocusChanged(has);
        focus = has;
        Native.focus(has);
        if (has && !paused) resumeGame();  // also when nothing was paused, as after the notification shade
    }

    @Override
    protected void onResume() {
        super.onResume();
        paused = false;
        if (focus && !running) resumeGame();
    }

    @Override
    protected void onPause() {
        super.onPause();
        paused = true;
        if (running) {
            running = false;
            view.onPause();  // returns when the GL thread stands still
            main.postDelayed(away, AWAY_EVERY_MS);
        }
    }

    private void resumeGame() {
        running = true;
        main.removeCallbacks(away);
        view.onResume();
    }

    private void goOnAway() {
        Native.away();
        main.postDelayed(away, AWAY_EVERY_MS);
    }

    /** From the native side, on any thread: "home", "newcontext" or "resize:800x540". */
    static void ask(String what) {
        activity.runOnUiThread(() -> {
            if (what.equals("home")) {
                activity.moveTaskToBack(true);
            } else if (what.equals("newcontext")) {
                activity.view.loseContext();
            } else if (what.startsWith("resize:")) {
                String[] size = what.substring("resize:".length()).split("x");
                activity.view.getHolder().setFixedSize(Integer.parseInt(size[0]), Integer.parseInt(size[1]));
            } else {
                throw new IllegalArgumentException(what);
            }
        });
    }

    /** From the native side: leaves the recorder only this way to a Context, or all of them when it is empty. */
    static void openWay(String way) {
        boolean all = way.isEmpty();
        BaseRobTopActivity.me = all || way.equals("launcher activity") ? new WeakReference<>(activity) : null;
        FMOD.init(all || way.equals("FMOD") ? activity : null);
    }

    private void unpack(String asset, File target) throws IOException {
        if (target.exists()) return;
        try (InputStream from = getAssets().open(asset); OutputStream to = new FileOutputStream(target)) {
            byte[] block = new byte[1 << 16];
            for (int count = from.read(block); count > 0; count = from.read(block)) to.write(block, 0, count);
        }
    }
}

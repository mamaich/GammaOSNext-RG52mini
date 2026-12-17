/*
 * MelonDsSfActivity: starts melonds-nano, the Nintendo DS emulator of the GammaOS Nano shell
 * (melonDS), from normal Android (RG52 Mini).
 *
 * In the nano shell, nano writes the ROM path to /data/system/nano_melonds_nano_rom.txt and
 * sets sys.gammaos.melonds_nano.start; init stops the shell and runs the emulator, which brings
 * the shell back when it exits. In normal Android the launcher (Daijisho) must stay, so this
 * activity does the nano part itself and sets sys.gammaos.melonds_nano.start_app instead
 * (melonds-nano.rc): the emulator takes the panel through DRM and has SurfaceFlinger hold its
 * presents meanwhile (sys.gammaos.nano.drm_active); nothing is restarted when the session ends.
 *
 * While the game runs we hold the foreground (and the screen on). melonds-nano reads the pad
 * from evdev itself, so the keys Android delivers as well must not reach the launcher under us;
 * HOME is kept from the framework for such a session in PhoneWindowManager. When the session
 * ends we finish, and the launcher is back. If the system takes the activity away, onDestroy
 * asks the emulator to quit (sys.gammaos.melonds_nano.quit): it writes its autosave and ends
 * the session as on SIGTERM. Killed outright, we leave the game running until it is quit as
 * usual (Home held); the launcher comes back then.
 */
package com.gammaos.melondssf;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemProperties;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import android.widget.TextView;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

public class MelonDsSfActivity extends Activity {
    private static final String TAG = "MelonDsSf";
    // The file melonds-nano --session reads the ROM path from (melonds-nano.rc).
    private static final String ROM_FILE = "/data/system/nano_melonds_nano_rom.txt";
    private static final String P_SESSION = "sys.gammaos.melonds_nano.session";
    private static final String P_HOST = "sys.gammaos.melonds_nano.host";
    // Seconds to wait for the session to come up before giving up.
    private static final int START_TIMEOUT_S = 20;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final Runnable mPoll = this::poll;
    // Back belongs to melonds-nano (on RG52 it switches the DS screens; Home is its menu and,
    // held, save and quit); if the framework finished us on Back, the game would go on with
    // nothing holding the foreground.
    private final OnBackInvokedCallback mNoOpBack = () -> { };
    private TextView mText;
    private boolean mStarted;
    private boolean mSawRunning;
    private boolean mFinishing;
    private int mWaited;
    private int mGoneTicks;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        // Shown until the emulator takes the panel, and for an error.
        mText = new TextView(this);
        mText.setText("Loading...");
        mText.setTextColor(Color.WHITE);
        mText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22);
        mText.setGravity(Gravity.CENTER);
        mText.setBackgroundColor(Color.BLACK);
        setContentView(mText);
        hideSystemUi();

        getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                OnBackInvokedDispatcher.PRIORITY_DEFAULT, mNoOpBack);

        String rom = romPath(getIntent());
        if (rom == null) {
            fail("Start DS games from Daijisho (Nintendo DS) or the GammaOS Nano shell");
            return;
        }
        if (!writeRomPath(rom)) {
            fail("Cannot pass the ROM to melonds-nano");
            return;
        }
        Log.i(TAG, "ROM " + rom);
    }

    // Daijishō passes {file.path} as the ROM extra; a plain file:// VIEW works as well.
    private static String romPath(Intent intent) {
        String rom = intent.getStringExtra("ROM");
        if (rom == null || rom.isEmpty()) {
            Uri data = intent.getData();
            if (data != null && "file".equals(data.getScheme())) rom = data.getPath();
        }
        return rom == null || rom.isEmpty() ? null : rom;
    }

    private static boolean writeRomPath(String rom) {
        File tmp = new File(ROM_FILE + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write((rom + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            Log.e(TAG, "writing " + tmp + ": " + e);
            return false;
        }
        tmp.setReadable(true, false);
        if (!tmp.renameTo(new File(ROM_FILE))) {
            Log.e(TAG, "renaming " + tmp + " to " + ROM_FILE + " failed");
            return false;
        }
        return true;
    }

    private void hideSystemUi() {
        getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        // singleTask: a second launch while a game runs only brings us back to the front.
        super.onNewIntent(intent);
        if (!mSawRunning || sessionRunning()) {
            Log.i(TAG, "already hosting a session, new launch ignored");
            return;
        }
        // Our session is over but we were still here (in the background when it ended, see
        // poll()): this launch is a new game. onResume() starts it.
        String rom = romPath(intent);
        if (rom == null || !writeRomPath(rom)) {
            fail("Cannot pass the ROM to melonds-nano");
            return;
        }
        Log.i(TAG, "ROM " + rom + " (a new session)");
        setIntent(intent);
        mText.setText("Loading...");
        mStarted = false;
        mSawRunning = false;
        mFinishing = false;
        mWaited = 0;
        mGoneTicks = 0;
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideSystemUi();
        if (!mStarted && !mFinishing) {
            mStarted = true;
            SystemProperties.set("sys.gammaos.melonds_nano.start_app", "1");
        }
        if (!mFinishing) {
            mHandler.removeCallbacks(mPoll);
            mHandler.postDelayed(mPoll, 1000);
        }
    }

    // (no onPause stop of the poll: the end of the session is watched in the background too.
    // A Home press as the game ends - the long Home that quits it - sends us to the back; with
    // the poll stopped we stayed, and the next launch from the launcher was taken for a
    // second launch of the old session and ignored)

    private boolean sessionRunning() {
        return "1".equals(SystemProperties.get(P_SESSION, "0"))
                && "app".equals(SystemProperties.get(P_HOST, ""));
    }

    // Finish once our session has come up and ended (melonds-nano clears the session flag
    // through init's session_done when it exits).
    private void poll() {
        if (sessionRunning()) {
            mSawRunning = true;
            mGoneTicks = 0;
        } else if (mSawRunning) {
            if (++mGoneTicks >= 2) {
                mFinishing = true;
                finish();
                return;
            }
        } else if (++mWaited >= START_TIMEOUT_S) {
            fail("melonds-nano did not start");
            return;
        }
        mHandler.postDelayed(mPoll, 1000);
    }

    private void fail(String message) {
        Log.w(TAG, message);
        mFinishing = true;
        mText.setText(message);
        mHandler.postDelayed(this::finish, 3000);
    }

    @Override
    protected void onDestroy() {
        mHandler.removeCallbacksAndMessages(null);
        // Taken away mid-game (the system closed us): let the emulator save and quit rather
        // than leave it owning the panel over the launcher.
        if (mStarted && !mFinishing && sessionRunning()) {
            Log.w(TAG, "destroyed during the session, asking melonds-nano to quit");
            SystemProperties.set("sys.gammaos.melonds_nano.quit", "1");
        }
        super.onDestroy();
    }

    // The pad belongs to melonds-nano while we are up; only volume stays with Android.
    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        switch (event.getKeyCode()) {
            case KeyEvent.KEYCODE_VOLUME_UP:
            case KeyEvent.KEYCODE_VOLUME_DOWN:
            case KeyEvent.KEYCODE_VOLUME_MUTE:
                return super.dispatchKeyEvent(event);
            default:
                return true;
        }
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        return true;
    }

    @Override
    public void onBackPressed() {
        // Swallowed, see mNoOpBack.
    }
}

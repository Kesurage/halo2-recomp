package org.halo2recomp.game;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;

/* The language restart (MainActivity.askRestart): runs in a process of its own (":restart", AndroidManifest.xml), so
 * it outlives the game's. It waits for the game's process to end (it quits by itself; ended after 5 s), opens the app
 * again from its launcher entry (SetupActivity, which goes on to the game), then ends its own process. Being an
 * activity on screen, it may start the next one (Android limits starts from the background). */
public class RestartActivity extends Activity {
    static final String EXTRA_PID = "pid";

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final int pid = getIntent().getIntExtra(EXTRA_PID, -1);
        new Thread(() -> {
            long until = System.currentTimeMillis() + 5000;
            while (pid > 0 && new java.io.File("/proc/" + pid).exists() && System.currentTimeMillis() < until) {
                try { Thread.sleep(100); } catch (InterruptedException e) { break; }
            }
            if (pid > 0 && new java.io.File("/proc/" + pid).exists()) android.os.Process.killProcess(pid);
            runOnUiThread(() -> {
                Intent i = getPackageManager().getLaunchIntentForPackage(getPackageName());
                if (i != null) {
                    i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                    startActivity(i);
                }
                finish();
                android.os.Process.killProcess(android.os.Process.myPid());
            });
        }).start();
    }
}

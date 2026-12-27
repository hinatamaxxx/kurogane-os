package com.kurogane.boot;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.net.wifi.WifiManager;
import android.util.Log;

public class BootReceiver extends BroadcastReceiver {
    private static final String TAG = "KuroganeBoot";

    @Override
    public void onReceive(Context context, Intent intent) {
        if (intent == null) return;
        Log.i(TAG, "BootReceiver onReceive: " + intent.getAction());

        if (!BootEngine.isAutoBootEnabled(context)) {
            Log.i(TAG, "Auto-boot disabled by user setting.");
            return;
        }
        if (BootEngine.isEscapeHatchPresent()) {
            Log.w(TAG, "DISABLE_AUTOBOOT escape hatch found! Skipping auto-boot.");
            return;
        }

        boolean wasWifiOn = false;
        try {
            WifiManager wm = (WifiManager) context.getApplicationContext().getSystemService(Context.WIFI_SERVICE);
            if (wm != null && wm.isWifiEnabled()) {
                wasWifiOn = true;
                wm.setWifiEnabled(false);
                Log.i(TAG, "Disabled stock Wi-Fi for clean kexec settle.");
            }
        } catch (Throwable t) {
            Log.w(TAG, "WifiManager disable failed: " + t.getMessage());
        }

        Intent act = new Intent(context, MainActivity.class);
        act.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                | Intent.FLAG_ACTIVITY_CLEAR_TOP
                | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        act.putExtra("from_boot", true);
        act.putExtra("was_wifi_on", wasWifiOn);
        context.startActivity(act);
    }
}

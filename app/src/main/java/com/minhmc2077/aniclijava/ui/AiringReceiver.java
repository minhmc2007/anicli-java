package com.minhmc2077.aniclijava.ui;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

import com.minhmc2077.aniclijava.data.AiringChecker;
import com.minhmc2077.aniclijava.util.AiringAlarm;

public final class AiringReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        if (Intent.ACTION_BOOT_COMPLETED.equals(intent.getAction())) {
            AiringAlarm.sync(context);
            AiringChecker.refreshAsync(context, null);
        }
    }
}

package com.minhmc2077.aniclijava.util;

import android.app.AlarmManager;
import android.app.PendingIntent;
import android.app.job.JobInfo;
import android.app.job.JobScheduler;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;

import com.minhmc2077.aniclijava.AiringJobService;
import com.minhmc2077.aniclijava.App;
import com.minhmc2077.aniclijava.data.AiringChecker;
import com.minhmc2077.aniclijava.ui.AiringReceiver;

/**
 * Periodic job for the airing check. JobScheduler owns the process lifetime,
 * so the check is not bound to a broadcast timeout.
 */
public final class AiringAlarm {
    private static final int JOB_ID = 4102;
    // Request code of the AlarmManager schedule used before the job existed.
    private static final int LEGACY_REQUEST_CODE = 4102;

    private AiringAlarm() {
    }

    /**
     * Keeps the job only while there is something to check: favourites for the
     * "new episode" badge, or anime with airing alerts enabled.
     */
    public static void sync(Context context) {
        cancelLegacyAlarm(context);
        boolean tracked = App.get().airing().hasSubscriptions()
                || !App.get().normalFavourites().getAll().isEmpty();
        if (tracked) {
            schedule(context);
        } else {
            cancel(context);
        }
    }

    public static void schedule(Context context) {
        JobScheduler scheduler = context.getSystemService(JobScheduler.class);
        if (scheduler == null) {
            return;
        }
        JobInfo job = new JobInfo.Builder(
                JOB_ID, new ComponentName(context, AiringJobService.class))
                .setPeriodic(AiringChecker.CHECK_INTERVAL_MS)
                .setRequiredNetworkType(JobInfo.NETWORK_TYPE_ANY)
                .setPersisted(true)
                .build();
        // Rescheduling an existing job resets its period; every process start
        // calls sync() and must not push the next run back.
        if (job.equals(scheduler.getPendingJob(JOB_ID))) {
            return;
        }
        try {
            scheduler.schedule(job);
        } catch (SecurityException ignored) {
            // Some OEM builds restrict scheduled jobs; the app start check
            // still refreshes the cache when it runs.
        }
    }

    public static void cancel(Context context) {
        JobScheduler scheduler = context.getSystemService(JobScheduler.class);
        if (scheduler != null) {
            scheduler.cancel(JOB_ID);
        }
    }

    private static void cancelLegacyAlarm(Context context) {
        AlarmManager manager = (AlarmManager) context.getSystemService(Context.ALARM_SERVICE);
        if (manager == null) {
            return;
        }
        Intent intent = new Intent(context, AiringReceiver.class);
        PendingIntent pending = PendingIntent.getBroadcast(
                context,
                LEGACY_REQUEST_CODE,
                intent,
                PendingIntent.FLAG_NO_CREATE | PendingIntent.FLAG_IMMUTABLE);
        if (pending == null) {
            return;
        }
        manager.cancel(pending);
        pending.cancel();
    }
}

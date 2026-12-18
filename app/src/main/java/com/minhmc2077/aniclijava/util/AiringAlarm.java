package com.minhmc2077.aniclijava.util;

import android.app.job.JobInfo;
import android.app.job.JobScheduler;
import android.content.ComponentName;
import android.content.Context;

import com.minhmc2077.aniclijava.AiringJobService;
import com.minhmc2077.aniclijava.App;
import com.minhmc2077.aniclijava.data.AiringChecker;

/**
 * Periodic job for the airing check. JobScheduler owns the process lifetime,
 * so the check is not bound to a broadcast timeout.
 */
public final class AiringAlarm {
    private static final int JOB_ID = 4102;

    private AiringAlarm() {
    }

    /**
     * Keeps the job only while there is something to check: favourites for the
     * "new episode" badge, or anime with airing alerts enabled.
     */
    public static void sync(Context context) {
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
}

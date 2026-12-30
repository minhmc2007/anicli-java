package com.minhmc2077.aniclijava;

import android.app.job.JobParameters;
import android.app.job.JobService;

import com.minhmc2077.aniclijava.data.AiringChecker;
import com.minhmc2077.aniclijava.util.AiringAlarm;

public final class AiringJobService extends JobService {
    @Override
    public boolean onStartJob(JobParameters params) {
        App.get().io().execute(() -> {
            try {
                AiringChecker.refreshInBackground(this);
            } catch (RuntimeException ignored) {
                // The next periodic run retries.
            } finally {
                jobFinished(params, false);
                AiringAlarm.sync(this);
            }
        });
        return true;
    }

    @Override
    public boolean onStopJob(JobParameters params) {
        // Lost a constraint or the system stopped the job: retry later.
        return true;
    }
}

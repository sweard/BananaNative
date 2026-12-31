package dev.nxnative.android;

import java.util.concurrent.Executor;
import java.util.function.IntConsumer;

/** One game per process. Only the UI thread posts events or reads the requested
 * pause state. No queued task holds an Activity across recreation. */
final class HostLifecycle {
    private final Executor worker;
    private final IntConsumer deliver;
    private boolean paused;

    HostLifecycle(Executor worker, IntConsumer deliver) {
        this.worker = worker;
        this.deliver = deliver;
    }

    void post(int event) {
        // Only these two events change g_pause in nxhost_lifecycle.
        if (event == 4 || event == 5) paused = event == 4;
        worker.execute(() -> deliver.accept(event));
    }

    boolean paused() { return paused; }

    // Audio focus uses the same native lock and must retain its order with resume.
    void audio(boolean interrupted, java.util.function.Consumer<Boolean> send) {
        worker.execute(() -> send.accept(interrupted));
    }
}

// Exercise the system workqueue through the public C APIs exported by libSystem.
typedef unsigned long long u64;
typedef void *pthread_t;
extern pthread_t pthread_self(void);
extern int pthread_main_np(void);
extern unsigned pthread_mach_thread_np(pthread_t);
extern int pthread_threadid_np(pthread_t, u64 *);
extern void *dispatch_get_global_queue(long, unsigned long);
extern void dispatch_async_f(void *, void *, void (*)(void *));
extern void *dispatch_semaphore_create(long);
extern long dispatch_semaphore_wait(void *, u64);
extern long dispatch_semaphore_signal(void *);
extern void dispatch_release(void *);
extern long write(int, const void *, unsigned long);

struct Job {
    void *done;
    unsigned main_port;
    u64 main_id;
    int value;
};

static void worker(void *context) {
    struct Job *job = context;
    unsigned port = pthread_mach_thread_np(pthread_self());
    u64 id = 0;
    if (!pthread_main_np() && port && port != job->main_port &&
        !pthread_threadid_np(0, &id) && id && id != job->main_id)
        job->value *= 2;
    dispatch_semaphore_signal(job->done);
}

int main(void) {
    pthread_t main_thread = pthread_self();
    struct Job job = {0};
    job.main_port = pthread_mach_thread_np(main_thread);
    if (!pthread_main_np() || !job.main_port ||
        pthread_threadid_np(0, &job.main_id) || !job.main_id) return 1;
    void *queue = dispatch_get_global_queue(0, 0);
    job.done = dispatch_semaphore_create(0);
    if (!queue || !job.done) return 2;

    // A second submission also exercises a parked worker if the kernel reuses it.
    for (int i = 1; i <= 2; ++i) {
        job.value = i;
        dispatch_async_f(queue, &job, worker);
        if (dispatch_semaphore_wait(job.done, ~(u64)0)) return 3;
        if (job.value != i * 2) return 4;
        u64 id = 0;
        if (!pthread_main_np() || pthread_self() != main_thread ||
            pthread_mach_thread_np(main_thread) != job.main_port ||
            pthread_threadid_np(0, &id) || id != job.main_id) return 5;
    }
    dispatch_release(job.done);
    static const char ok[] = "dispatch ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 6;
}

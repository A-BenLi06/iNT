// Link the device's libdispatch and ulock APIs via the libSystem umbrella.
typedef unsigned long long u64;
extern void *dispatch_get_global_queue(long, unsigned long);
extern u64 dispatch_time(u64, long long);
extern void dispatch_after_f(u64, void *, void *, void (*)(void *));
extern int pthread_main_np(void);
extern int __ulock_wait2(unsigned, void *, u64, u64, u64);
extern int __ulock_wake(unsigned, void *, u64);
extern long write(int, const void *, unsigned long);

enum { compare_wait = 1, no_errno = 0x01000000, delay_ns = 500000000 };
struct Job {
    u64 deadline;
    _Atomic unsigned state;
};

static void fire(void *context) {
    struct Job *job = context;
    int valid = !pthread_main_np() && dispatch_time(0, 0) >= job->deadline;
    job->state = valid ? 1 : 2;
    __ulock_wake(compare_wait | no_errno, &job->state, 0);
}

int main(void) {
    static struct Job job;
    void *queue = dispatch_get_global_queue(0, 0);
    if (!queue || !pthread_main_np()) return 1;
    job.deadline = dispatch_time(0, delay_ns);
    dispatch_after_f(job.deadline, queue, &job, fire);
    while (!job.state) {
        int rc = __ulock_wait2(compare_wait | no_errno, &job.state, 0, 3000000000ull, 0);
        if (rc < 0 && !job.state) return 2;
    }
    if (job.state != 1 || !pthread_main_np()) return 3;
    static const char ok[] = "after ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 4;
}

// Darwin LP64 opaque types from libpthread's sys/_pthread/_pthread_types.h.
typedef struct { long sig; char storage[56]; } pthread_mutex_t;
typedef struct { long sig; char storage[8]; } pthread_mutexattr_t;
typedef struct { long sig; char storage[40]; } pthread_cond_t;
struct timespec { long tv_sec, tv_nsec; };
typedef unsigned long long u64;
extern int pthread_mutexattr_init(pthread_mutexattr_t *);
extern int pthread_mutexattr_setpolicy_np(pthread_mutexattr_t *, int);
extern int pthread_mutexattr_settype(pthread_mutexattr_t *, int);
extern int pthread_mutexattr_destroy(pthread_mutexattr_t *);
extern int pthread_mutex_init(pthread_mutex_t *, const pthread_mutexattr_t *);
extern int pthread_mutex_lock(pthread_mutex_t *);
extern int pthread_mutex_unlock(pthread_mutex_t *);
extern int pthread_mutex_destroy(pthread_mutex_t *);
extern int pthread_cond_init(pthread_cond_t *, const void *);
extern int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
extern int pthread_cond_timedwait_relative_np(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
extern int pthread_cond_signal(pthread_cond_t *);
extern int pthread_cond_broadcast(pthread_cond_t *);
extern int pthread_cond_destroy(pthread_cond_t *);
extern int pthread_main_np(void);
extern void *dispatch_get_global_queue(long, unsigned long);
extern void dispatch_async_f(void *, void *, void (*)(void *));
extern void *dispatch_semaphore_create(long);
extern long dispatch_semaphore_wait(void *, u64);
extern long dispatch_semaphore_signal(void *);
extern u64 dispatch_time(u64, long long);
extern void dispatch_release(void *);
extern long write(int, const void *, unsigned long);

enum { firstfit = 3, errorcheck = 1, timedout = 60, workers = 3 };
static pthread_mutex_t lock;
static pthread_cond_t condition;
static void *ready, *done;
static int permits, completed;
static _Atomic int failure;

static void waiter(void *context) {
    if (pthread_main_np() || pthread_mutex_lock(&lock)) {
        failure = 1;
        dispatch_semaphore_signal(ready);
    } else {
        // After seeing ready, main must take the same mutex before signaling.
        // Thus the last worker cannot miss its wakeup between these calls.
        dispatch_semaphore_signal(ready);
        while (!permits) {
            if (pthread_cond_wait(&condition, &lock)) {
                failure = 1;
                break;
            }
        }
        if (permits) {
            --permits;
            ++completed;
        }
        // An error-checking mutex rejects unlock by a non-owner.
        if (pthread_mutex_unlock(&lock)) failure = 1;
    }
    dispatch_semaphore_signal(done);
}

static long wait_for(void *semaphore) {
    return dispatch_semaphore_wait(semaphore, dispatch_time(0, 3000000000LL));
}

int main(void) {
    // As in mutex.c, force libpthread onto the psynch implementation.
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) || pthread_mutexattr_setpolicy_np(&attr, firstfit) ||
        pthread_mutexattr_settype(&attr, errorcheck) || pthread_mutex_init(&lock, &attr) ||
        pthread_mutexattr_destroy(&attr) || pthread_cond_init(&condition, 0)) return 1;
    void *queue = dispatch_get_global_queue(0, 0);
    ready = dispatch_semaphore_create(0);
    done = dispatch_semaphore_create(0);
    if (!queue || !ready || !done) return 2;
    for (int i = 0; i < workers; ++i) {
        dispatch_async_f(queue, 0, waiter);
        if (wait_for(ready) || failure) return 3;
    }
    if (pthread_mutex_lock(&lock)) return 4;
    permits = 1;
    if (pthread_cond_signal(&condition) || pthread_mutex_unlock(&lock)) return 5;
    if (wait_for(done) || failure || pthread_mutex_lock(&lock)) return 6;
    if (completed != 1 || permits) return 7;
    permits = workers - 1;
    if (pthread_cond_broadcast(&condition) || pthread_mutex_unlock(&lock)) return 8;
    for (int i = 1; i < workers; ++i) if (wait_for(done) || failure) return 9;
    if (pthread_mutex_lock(&lock) || completed != workers || permits) return 10;
    // Reuse the condition after the broadcast. With no other signalers
    // left the nonzero relative timeout must expire and reacquire the lock.
    const struct timespec delay = {0, 20000000};
    u64 deadline = dispatch_time(0, delay.tv_nsec);
    if (pthread_cond_timedwait_relative_np(&condition, &lock, &delay) != timedout) return 11;
    if (dispatch_time(0, 0) < deadline || pthread_mutex_unlock(&lock)) return 12;
    if (pthread_cond_destroy(&condition) || pthread_mutex_destroy(&lock)) return 13;
    dispatch_release(ready);
    dispatch_release(done);
    static const char ok[] = "condition ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 14;
}

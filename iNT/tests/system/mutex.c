// Use the installed libpthread and libdispatch. Darwin's LP64 opaque types
// have a long signature followed by the storage from _pthread_types.h.
typedef struct { long sig; char storage[56]; } pthread_mutex_t;
typedef struct { long sig; char storage[8]; } pthread_mutexattr_t;
extern int pthread_mutexattr_init(pthread_mutexattr_t *);
extern int pthread_mutexattr_setpolicy_np(pthread_mutexattr_t *, int);
extern int pthread_mutexattr_settype(pthread_mutexattr_t *, int);
extern int pthread_mutexattr_destroy(pthread_mutexattr_t *);
extern int pthread_mutex_init(pthread_mutex_t *, const pthread_mutexattr_t *);
extern int pthread_mutex_lock(pthread_mutex_t *);
extern int pthread_mutex_trylock(pthread_mutex_t *);
extern int pthread_mutex_unlock(pthread_mutex_t *);
extern int pthread_mutex_destroy(pthread_mutex_t *);
extern int pthread_main_np(void);
extern void *dispatch_get_global_queue(long, unsigned long);
extern void dispatch_async_f(void *, void *, void (*)(void *));
extern void *dispatch_semaphore_create(long);
extern long dispatch_semaphore_wait(void *, unsigned long long);
extern long dispatch_semaphore_signal(void *);
extern void dispatch_release(void *);

enum { PTHREAD_MUTEX_POLICY_FIRSTFIT_NP = 3, PTHREAD_MUTEX_ERRORCHECK = 1, EBUSY = 16 };
static pthread_mutex_t lock;
static _Atomic int phase;
static int value;

static void contender(void *done) {
    int ok = 0;
    if (!pthread_main_np() && pthread_mutex_trylock(&lock) == EBUSY) {
        phase = 1;
        if (!pthread_mutex_lock(&lock)) {
            ++value;
            ok = !pthread_mutex_unlock(&lock);
        }
    }
    phase = ok ? 2 : -1;
    dispatch_semaphore_signal(done);
}

int main(void) {
    // A normal private first-fit mutex can use ulock. ERRORCHECK forces
    // the psynch slow path for a contended first-fit lock.
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) ||
        pthread_mutexattr_setpolicy_np(&attr, PTHREAD_MUTEX_POLICY_FIRSTFIT_NP) ||
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK) ||
        pthread_mutex_init(&lock, &attr) || pthread_mutexattr_destroy(&attr)) return 1;
    void *queue = dispatch_get_global_queue(0, 0);
    void *done = dispatch_semaphore_create(0);
    if (!queue || !done || pthread_mutex_lock(&lock)) return 2;
    dispatch_async_f(queue, done, contender);
    while (!phase) { }
    if (phase != 1) return 3;
    value = 41;
    if (pthread_mutex_unlock(&lock)) return 4;
    if (dispatch_semaphore_wait(done, ~0ull) || phase != 2 || value != 42) return 5;
    dispatch_release(done);
    return pthread_mutex_destroy(&lock) ? 6 : 0;
}

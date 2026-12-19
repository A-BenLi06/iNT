// Exercise libSystem's joinable pthread path independently of libdispatch.
typedef void *pthread_t;
extern int pthread_create(pthread_t *, const void *, void *(*)(void *), void *);
extern int pthread_join(pthread_t, void **);
extern pthread_t pthread_self(void);
extern int pthread_main_np(void);
extern unsigned pthread_mach_thread_np(pthread_t);
extern int pthread_threadid_np(pthread_t, unsigned long long *);
extern long write(int, const void *, unsigned long);

struct Result {
    pthread_t self;
    unsigned long long id;
    unsigned port;
    int on_main;
};

static void *worker(void *arg) {
    struct Result *result = arg;
    result->self = pthread_self();
    result->port = pthread_mach_thread_np(result->self);
    if (pthread_threadid_np(0, &result->id)) return 0;
    result->on_main = pthread_main_np();
    return &result->on_main;
}

// Force two simultaneous pthreads and a join on a still-running thread.
static _Atomic unsigned ready, proceed;
static void *parallel(void *arg) {
    ++ready;
    while (!proceed) {}
    return worker(arg);
}

int main(void) {
    pthread_t main_thread = pthread_self();
    if (!main_thread || !pthread_main_np()) return 1;
    struct Result pair[2];
    pthread_t children[2];
    for (int i = 0; i < 2; ++i)
        if (pthread_create(children + i, 0, parallel, pair + i)) return 3;
    while (ready != 2) {}
    proceed = 1;
    for (int i = 0; i < 2; ++i) {
        void *value;
        if (pthread_join(children[i], &value) || value != &pair[i].on_main) return 4;
        if (pair[i].on_main || children[i] != pair[i].self) return 5;
    }
    if (pair[0].id == pair[1].id || pair[0].port == pair[1].port) return 6;

    // Exceed the 32 worker slots, but only require one worker at a time.
    // Each join must return this round's pointer, even if pthread_t is reused.
    enum { rounds = 40 };
    struct Result results[rounds];
    for (int i = 0; i < rounds; ++i) {
        struct Result *result = &results[i];
        result->self = 0;
        result->on_main = -1;
        pthread_t thread = 0;
        void *value = 0;
        if (pthread_create(&thread, 0, worker, result)) return 10 + i;
        if (!thread || thread == main_thread) return 130 + i;
        if (pthread_join(thread, &value)) return 50 + i;
        if (value != &result->on_main) return 90 + i;
        if (result->self != thread) return 130 + i;
        if (result->on_main) return 170 + i;
        if (!result->port || !result->id || (i && results[i - 1].id == result->id)) return 7;
        if (!pthread_main_np() || pthread_self() != main_thread) return 210 + i;
    }
    static const char ok[] = "pthread ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 2;
}

// A guest thread must lose its exclusive reservation across a context switch.
extern void *dispatch_get_global_queue(long, unsigned long);
extern void dispatch_async_f(void *, void *, void (*)(void *));

// Keep the handshake outside the exclusive reservation granule.
static _Alignas(2048) _Atomic unsigned long value;
static _Alignas(2048) _Atomic int phase;

static void writer(void *unused) {
    (void)unused;
    while (!phase) { }
    value = 39;
    value = 0;
    phase = 2;
}

static unsigned long load_exclusive(void) {
    unsigned long old;
    __asm__ volatile("ldaxr %0, [%1]" : "=r"(old) : "r"(&value) : "memory");
    return old;
}

static unsigned store_exclusive(unsigned long next) {
    unsigned status;
    __asm__ volatile("stlxr %w0, %1, [%2]" : "=&r"(status) : "r"(next), "r"(&value) : "memory");
    return status;
}

int main(void) {
    void *queue = dispatch_get_global_queue(0, 0);
    if (!queue) return 1;
    dispatch_async_f(queue, 0, writer);

    // Only ordinary atomic loads and stores between LDAXR and STLXR.
    // The worker must run in between and restore the original value.
    unsigned long old = load_exclusive();
    phase = 1;
    while (phase != 2) { }
    unsigned status = store_exclusive(81);
    if (old) return 2;
    if (status != 1 || value) return 3;

    // Acquiring a fresh reservation must still work.
    do {
        if (load_exclusive()) return 4;
    } while (store_exclusive(81));
    return value == 81 ? 0 : 5;
}

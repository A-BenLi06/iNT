extern long read_seed(void);
static volatile long state;

__attribute__((constructor))
static void initialize(void) {
    state += read_seed() + 3;
}

long add(long a, long b) {
    return a + b + state;
}

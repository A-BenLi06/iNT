static volatile long state;

__attribute__((constructor))
static void initialize(void) {
    state += 7;
}

long add(long a, long b) {
    return a + b + state;
}

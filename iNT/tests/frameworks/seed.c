static volatile long seed;

__attribute__((constructor))
static void initialize(void) {
    seed += 11;
}

long read_seed(void) {
    return seed;
}

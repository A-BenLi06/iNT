extern long add(long a, long b);
static volatile long state;

__attribute__((constructor))
static void initialize(void) {
    state = add(1, 2);
}

int main(void) {
    return (int)add(state, 3);
}

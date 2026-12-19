// Exercise an eager external function pointer and a local rebase.
extern long add(long a, long b);
long (*volatile operation)(long, long) = add;
static long bias = 55;
long *volatile value = &bias;

int main(int argc, char **argv) {
    (void)argv;
    return (int)operation(argc, *value);
}

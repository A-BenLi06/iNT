int main(int argc, char **argv) {
    if (argc > 1 && argv[1][0] == 's') __asm__ volatile("svc #0");
    for (;;) __asm__ volatile("nop");
}

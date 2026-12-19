#include "calls.h"

int main(int argc, char **argv) {
    const char greeting[] = "Hello from ARM64 iOS!\n";
    if (output(1, greeting, sizeof greeting - 1) != sizeof greeting - 1) return 1;
    for (int i = 1; i < argc; ++i) {
        word n = 0;
        while (argv[i][n]) ++n;
        if (output(1, argv[i], n) != (long)n || output(1, "\n", 1) != 1) return 2;
    }
    return 42;
}

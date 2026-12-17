// Exercise the original display service client, including bootstrap lookup.
extern int BKSDisplayServicesGetMainScreenInfo(float *, float *, float *, float *);
extern long write(int, const void *, unsigned long);

int main(void) {
    float values[4] = {0};
    if (BKSDisplayServicesGetMainScreenInfo(values, values + 1, values + 2, values + 3)) return 1;
    return write(1, values, sizeof values) == sizeof values ? 0 : 2;
}

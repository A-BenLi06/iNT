#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <unicorn/unicorn.h>

extern uint32_t *iuwp_attach_budget(uc_engine *, uint32_t, uint64_t, uint64_t, bool);

enum { CODE = 0x100000, DATA = 0x200000 };
static const uint32_t instructions[] = {
    0xf9000001, /* str x1, [x0] */
    0xf9000402, /* str x2, [x0, #8] */
    0x17fffffe, /* b CODE */
};

static void checked(uc_err status) {
    if (status != UC_ERR_OK) {
        fprintf(stderr, "Unicorn error: %s\n", uc_strerror(status));
        exit(1);
    }
}

static uc_engine *prepare(void) {
    uc_engine *uc;
    checked(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    checked(uc_mem_map(uc, CODE, 0x1000, UC_PROT_ALL));
    checked(uc_mem_map(uc, DATA, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    checked(uc_mem_write(uc, CODE, instructions, sizeof(instructions)));
    uint64_t addr = DATA, first = 123, second = 456;
    checked(uc_reg_write(uc, UC_ARM64_REG_X0, &addr));
    checked(uc_reg_write(uc, UC_ARM64_REG_X1, &first));
    checked(uc_reg_write(uc, UC_ARM64_REG_X2, &second));
    return uc;
}

static void stop_first_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                             int size, int64_t value, void *context) {
    (void)type;
    if (++*(int *)context != 1 || address != DATA || size != 8 || value != 123) {
        fprintf(stderr, "Unexpected write before synchronous stop\n");
        exit(2);
    }
    checked(uc_emu_stop(uc));
}

int main(void) {
    uc_engine *uc = prepare();
    iuwp_attach_budget(uc, 0, 0, 0, true);
    int hits = 0;
    uc_hook hook;
    checked(uc_hook_add(uc, &hook, UC_HOOK_MEM_WRITE, stop_first_write,
                        &hits, DATA, DATA + 15));
    /* Stop before the branch even if the tested store callback is broken. */
    checked(uc_emu_start(uc, CODE, CODE + 2 * sizeof(instructions[0]), 0, 0));
    uint64_t pc = 0, values[2] = {0};
    checked(uc_reg_read(uc, UC_ARM64_REG_PC, &pc));
    checked(uc_mem_read(uc, DATA, values, sizeof(values)));
    printf("synchronous stop: callbacks=%d pc=%llx values=%llu,%llu\n",
           hits, (unsigned long long)pc,
           (unsigned long long)values[0], (unsigned long long)values[1]);
    if (hits != 1 || pc != CODE || values[0] != 123 || values[1] != 0) {
        return 3;
    }
    checked(uc_close(uc));

    uc = prepare(); /* Public engine keeps its asynchronous timer and original store checks. */
    checked(uc_emu_start(uc, CODE, CODE + sizeof(instructions), 30000, 0));
    size_t timed_out = 0;
    checked(uc_query(uc, UC_QUERY_TIMEOUT, &timed_out));
    printf("asynchronous timeout: %zu\n", timed_out);
    if (!timed_out) {
        return 4;
    }
    checked(uc_close(uc));
    return 0;
}

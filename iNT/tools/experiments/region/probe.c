#include "state.h"
#include <windows.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>

#define REQUIRE(ok) do { if (!(ok)) { \
    fprintf(stderr, "failed at %d: %s\n", __LINE__, #ok); exit(1); \
} } while (0)
#define CHECK(call) do { uc_err err = (call); if (err != UC_ERR_OK) { \
    fprintf(stderr, "%s: %s\n", #call, uc_strerror(err)); exit(1); \
} } while (0)

static Bucket table[TABLE_COUNT];
static Run separate, region;
static LARGE_INTEGER frequency;

static int64_t tick(void) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

static double elapsed_ns(int64_t begin) {
    return (tick() - begin) * 1e9 / frequency.QuadPart;
}

static State input(unsigned depth, uint64_t key) {
    State s = {.pc = ENTRY, .nzcv = 0x90000000, .blocks = 4096, .instructions = 8192};
    s.x[1] = key;
    s.x[10] = TABLE_BASE;
    s.x[13] = TABLE_BASE + sizeof(Bucket) * (depth - 1);
    return s;
}

static int equal(const State *a, const State *b) {
    return !memcmp(a->x, b->x, sizeof(a->x)) && a->pc == b->pc &&
           a->nzcv == b->nzcv && a->blocks == b->blocks && a->instructions == b->instructions;
}

// Differential oracle only. Stop *before* any block that exceeds the quota.
static void charge(uc_engine *uc, uint64_t pc, uint32_t bytes, void *data) {
    State *s = data;
    if (pc == FOUND || pc == EMPTY || pc == WRAP) return;
    REQUIRE(pc == ENTRY || pc == ENTRY + 24 || pc == ENTRY + 28);
    REQUIRE(bytes == (pc == ENTRY ? 12 : pc == ENTRY + 24 ? 4 : 8));
    if (!s->blocks || s->instructions < bytes / 4) {
        CHECK(uc_emu_stop(uc));
        return;
    }
    --s->blocks;
    s->instructions -= bytes / 4;
}

static uc_engine *open_fixture(const wchar_t *file) {
    uint8_t code[24];
    FILE *f = _wfopen(file, L"rb");
    REQUIRE(f && fread(code, 1, sizeof(code), f) == sizeof(code) && fgetc(f) == EOF);
    fclose(f);
    uc_engine *uc;
    CHECK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    CHECK(uc_ctl_set_page_size(uc, 16384u));
    CHECK(uc_mem_map(uc, IMAGE_BASE, 16384, UC_PROT_READ | UC_PROT_EXEC));
    CHECK(uc_mem_write(uc, ENTRY, code, 12));
    CHECK(uc_mem_write(uc, ENTRY + 24, code + 12, 12));
    CHECK(uc_mem_map(uc, TABLE_BASE, sizeof(table), UC_PROT_READ));
    CHECK(uc_mem_write(uc, TABLE_BASE, table, sizeof(table)));
    return uc;
}

static unsigned verify(const wchar_t *file) {
    uc_engine *uc = open_fixture(file);
    uint64_t exits[] = {FOUND, EMPTY, WRAP};
    CHECK(uc_ctl_exits_enable(uc));
    CHECK(uc_ctl_set_exits(uc, exits, 3));
    State ref;
    uc_hook hook;
    CHECK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, (void *)charge, &ref, 1, 0));

    // Hit on first probe, delayed hit, wrap, empty, high bit and signed overflow.
    State cases[] = {input(1, 1), input(4, 1), input(8, UINT64_MAX),
                     input(100, 1), input(101, 1), input(1024, table[100].key)};
    unsigned checked = 0;
    for (unsigned k = 0; k < sizeof(cases) / sizeof(*cases); ++k) {
        State complete;
        for (int quota = 64; quota >= 0; --quota) {
            State start = cases[k];
            if (quota < 32) start.instructions = quota;
            else if (quota < 64) start.blocks = quota - 32;
            for (unsigned i = 0; i < 18; ++i)
                CHECK(uc_reg_write(uc, UC_ARM64_REG_X0 + i, &start.x[i]));
            CHECK(uc_reg_write(uc, UC_ARM64_REG_NZCV, &start.nzcv));
            ref = start;
            CHECK(uc_emu_start(uc, start.pc, 0, 0, 0));
            for (unsigned i = 0; i < 18; ++i)
                CHECK(uc_reg_read(uc, UC_ARM64_REG_X0 + i, &ref.x[i]));
            CHECK(uc_reg_read(uc, UC_ARM64_REG_NZCV, &ref.nzcv));
            CHECK(uc_reg_read(uc, UC_ARM64_REG_PC, &ref.pc));
            State a = start, b = start;
            separate(&a, table);
            region(&b, table);
            if (!equal(&a, &ref) || !equal(&b, &ref)) {
                fprintf(stderr, "case %u quota %d, expected PC %llx, got %llx / %llx\n",
                        k, quota, ref.pc, a.pc, b.pc);
                exit(1);
            }
            // Refill the original quota and resume at the exact saved PC.
            // Already-complete cases must leave the external PC untouched.
            if (quota == 64) complete = ref;
            a.blocks += cases[k].blocks - start.blocks;
            a.instructions += cases[k].instructions - start.instructions;
            b = a;
            separate(&a, table);
            region(&b, table);
            REQUIRE(equal(&a, &complete) && equal(&b, &complete));
            ++checked;
        }
    }
    CHECK(uc_close(uc));
    uint64_t bad[] = {TABLE_BASE - 16, TABLE_BASE + 1, TABLE_BASE + sizeof(table)};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        State s = input(1, 1);
        s.x[13] = bad[i];
        State a = s, b = s;
        separate(&a, table);
        region(&b, table);
        REQUIRE(equal(&a, &s) && equal(&b, &s));
    }
    return checked;
}

// Re-enter the unmodified three guest blocks without timing a host/guest
// crossing per lookup. Like src/execution/unicorn.cpp, poll after 256 translated blocks.
extern uint32_t *iuwp_attach_budget(uc_engine *, uint32_t, uint64_t, uint64_t, bool);
static const uint32_t seed = 0x7fff7fff - (256u << 16) - 0x7fff;
static uint32_t *counter, polls_left;

static void poll_budget(uc_engine *uc, uint64_t pc, uint32_t bytes, void *data) {
    (void)uc; (void)pc; (void)data;
    REQUIRE(polls_left > 0);
    --polls_left;
    *counter = seed + (1u << 16) + bytes / 4;
}

static uc_engine *open_loop(const wchar_t *file) {
    uc_engine *uc = open_fixture(file);
    uint32_t reset = 0xaa0e03ed; // mov x13, x14
    uint32_t repeat[] = {
        0xd10005ef, // sub x15, x15, #1
        0xb4ffff4f, // cbz x15, ENTRY-8
        0x17fffffa, // b ENTRY-4
    };
    CHECK(uc_mem_write(uc, ENTRY - 4, &reset, sizeof(reset)));
    CHECK(uc_mem_write(uc, FOUND, repeat, sizeof(repeat)));
    counter = iuwp_attach_budget(uc, seed, 0, 0, true);
    uc_hook hook;
    CHECK(uc_hook_add(uc, &hook, UC_HOOK_BLOCK, (void *)poll_budget, NULL, 1, 0));
    return uc;
}

static double measure_uc(uc_engine *uc, unsigned depth, unsigned count) {
    State s = input(depth, 1);
    uint64_t remaining = count, pc = 0;
    CHECK(uc_reg_write(uc, UC_ARM64_REG_X1, &s.x[1]));
    CHECK(uc_reg_write(uc, UC_ARM64_REG_X10, &s.x[10]));
    CHECK(uc_reg_write(uc, UC_ARM64_REG_X14, &s.x[13]));
    CHECK(uc_reg_write(uc, UC_ARM64_REG_X15, &remaining));
    *counter = seed;
    unsigned limit = count * (3 * depth + 2) / 256 + 2;
    polls_left = limit;
    int64_t begin = tick();
    CHECK(uc_emu_start(uc, ENTRY - 4, ENTRY - 8, 0, 0));
    double ns = elapsed_ns(begin);
    CHECK(uc_reg_read(uc, UC_ARM64_REG_PC, &pc));
    CHECK(uc_reg_read(uc, UC_ARM64_REG_X15, &remaining));
    CHECK(uc_reg_read(uc, UC_ARM64_REG_X17, &s.x[17]));
    REQUIRE(pc == ENTRY - 8 && remaining == 0 && s.x[17] == table[0].value);
    if (count >= 256) REQUIRE(polls_left < limit);
    return ns / count;
}

static double measure(Run run, unsigned depth, unsigned count) {
    State initial = input(depth, 1), s = initial;
    int64_t begin = tick();
    for (unsigned i = 0; i < count; ++i) {
        s.x[13] = initial.x[13];
        s.pc = ENTRY;
        s.blocks = initial.blocks;
        s.instructions = initial.instructions;
        run(&s, table);
    }
    double ns = elapsed_ns(begin);
    REQUIRE(s.pc == FOUND && s.x[17] == table[0].value);
    REQUIRE(s.blocks == initial.blocks - (3 * depth - 2));
    REQUIRE(s.instructions == initial.instructions - (6 * depth - 3));
    return ns / count;
}

int wmain(int argc, wchar_t **argv) {
    REQUIRE(argc == 2 || argc == 3);
    QueryPerformanceFrequency(&frequency);
    for (unsigned i = 0; i < TABLE_COUNT; ++i)
        table[i] = (Bucket){UINT64_MAX - i, i + 1};
    table[99].key = 0;
    table[100].key = UINT64_C(0x8000000000000000);
    int64_t begin = tick();
    if (argc == 3 && wcscmp(argv[1], L"--jit") == 0) {
        uc_engine *uc = open_loop(argv[2]);
        double first_ns = measure_uc(uc, 4, 1);
        printf("{\"pid\":%lu,\"setup_and_lookup_us\":%.3f,\"emu_start_us\":%.3f}\n",
               GetCurrentProcessId(), elapsed_ns(begin) / 1000, first_ns / 1000);
        CHECK(uc_close(uc));
        return 0;
    }
    HMODULE dll = LoadLibraryExW(argv[1], NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    REQUIRE(dll);
    separate = (Run)(void *)GetProcAddress(dll, "separate");
    region = (Run)(void *)GetProcAddress(dll, "region");
    REQUIRE(separate && region);
    State s = input(4, 1);
    region(&s, table);
    double first = elapsed_ns(begin);
    REQUIRE(s.pc == FOUND && s.x[17] == table[0].value);
    printf("{\"pid\":%lu,\"load_and_lookup_us\":%.3f", GetCurrentProcessId(), first / 1000);
    if (argc == 3) {
        printf(",\"oracle_cases\":%u,\"guard_cases\":3,\"timings\":[", verify(argv[2]));
        uc_engine *uc = open_loop(argv[2]);
        const unsigned depths[] = {1, 2, 8, 64};
        for (unsigned i = 0; i < sizeof(depths) / sizeof(*depths); ++i) {
            unsigned depth = depths[i], count = 1000000 / depth;
            measure(separate, depth, 1024);
            measure(region, depth, 1024);
            measure_uc(uc, depth, 1024);
            for (unsigned j = 0; j < 8; ++j) {
                double a, b, c;
                if (j % 2 == 0) {
                    a = measure(separate, depth, count);
                    b = measure(region, depth, count);
                    c = measure_uc(uc, depth, count);
                } else {
                    c = measure_uc(uc, depth, count);
                    b = measure(region, depth, count);
                    a = measure(separate, depth, count);
                }
                printf("%s{\"depth\":%u,\"count\":%u,\"separate_ns\":%.3f,"
                       "\"region_ns\":%.3f,\"unicorn_loop_ns\":%.3f}",
                       i || j ? "," : "", depth, count, a, b, c);
            }
        }
        CHECK(uc_close(uc));
        printf("]");
    }
    printf("}\n");
    FreeLibrary(dll);
    return 0;
}

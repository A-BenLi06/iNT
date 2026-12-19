#pragma once
#include <stdint.h>

// Fixture ABI. The only guest memory available to either backend is this
// immutable array of pairs, with guest addresses independent of the host.
#define TABLE_BASE UINT64_C(0x200000)
#define TABLE_COUNT 1024
#define IMAGE_BASE UINT64_C(0x188000000)
#define ENTRY (IMAGE_BASE + 0x83c)
#define FOUND (IMAGE_BASE + 0x848)
#define EMPTY (IMAGE_BASE + 0xca0)
#define WRAP (IMAGE_BASE + 0x860)

typedef struct {
    uint64_t value, key;
} Bucket;

typedef struct {
    uint64_t x[18], pc;
    uint32_t nzcv, blocks, instructions;
} State;

typedef void (*Run)(State *, const Bucket *);

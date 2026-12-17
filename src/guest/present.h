// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>

#define IUWP_DISPLAY_SERVICE "org.iuwp.display"
#define IUWP_PRESENT_FRAME 1u
#define IUWP_POLL_POINTER 2u
#define IUWP_BGRA_PREMULTIPLIED 1u

#define IUWP_POINTER_DOWN 1u
#define IUWP_POINTER_MOVE 2u
#define IUWP_POINTER_UP 3u
#define IUWP_POINTER_CANCEL 4u

// Coordinates are fractions of the displayed image, with (0,0) at top left.
// time_ns uses the same monotonic epoch as the guest Mach clock.
typedef struct {
    uint32_t phase, id;
    float x, y;
    uint64_t time_ns;
} IuwpPointer;

#ifdef __cplusplus
extern "C" {
#endif

// Submit premultiplied BGRA8 pixels synchronously. Stride is in bytes.
// Keep the buffer readable and unchanged until this call returns. Zero means success.
int iuwp_submit_frame(const void *bgra, unsigned width, unsigned height, unsigned stride);

// Nonblocking. Returns 1 for an event, 0 for an empty queue, -1 on error.
int iuwp_poll_pointer(IuwpPointer *event);

#ifdef __cplusplus
}
#endif

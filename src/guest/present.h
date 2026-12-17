// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#define IUWP_DISPLAY_SERVICE "org.iuwp.display"
#define IUWP_PRESENT_FRAME 1u
#define IUWP_BGRA_PREMULTIPLIED 1u

#ifdef __cplusplus
extern "C" {
#endif

// Submit premultiplied BGRA8 pixels synchronously. Stride is in bytes.
// Keep the buffer readable and unchanged until this call returns. Zero means success.
int iuwp_submit_frame(const void *bgra, unsigned width, unsigned height, unsigned stride);

#ifdef __cplusplus
}
#endif

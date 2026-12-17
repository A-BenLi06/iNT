// SPDX-License-Identifier: GPL-3.0-or-later
#include "present.h"
#include <stddef.h>
#include <stdint.h>

extern uint32_t bootstrap_port, mach_task_self_;
extern int bootstrap_look_up(uint32_t, const char *, uint32_t *);
extern uint32_t mach_reply_port(void);
extern int mach_msg(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
extern int mach_port_mod_refs(uint32_t, uint32_t, int, int);
extern int mach_port_deallocate(uint32_t, uint32_t);

typedef struct { uint32_t bits, size, remote, local, voucher, id; } Header;
typedef struct {
    Header header;
    uint32_t ndr[2];
    uint64_t address;
    uint32_t width, height, stride, format;
} Request;
typedef struct {
    Header header;
    uint32_t ndr[2];
    int32_t result;
} Reply;
_Static_assert(sizeof(Header) == 24 && sizeof(Request) == 56 && offsetof(Request, address) == 32 &&
               offsetof(Request, width) == 40 && offsetof(Request, format) == 52, "display request ABI");
_Static_assert(sizeof(Reply) == 36 && offsetof(Reply, result) == 32, "display reply ABI");

enum {
    copy_send = 19, make_send_once = 21, receive_right = 1,
    send_msg = 1, receive_msg = 2, receive_timeout = 0x100
};

int iuwp_submit_frame(const void *bgra, unsigned width, unsigned height, unsigned stride) {
    if (!bgra || !width || !height || width > stride / 4 || !bootstrap_port || !mach_task_self_) return -1;
    uint32_t server = 0;
    int status = bootstrap_look_up(bootstrap_port, IUWP_DISPLAY_SERVICE, &server);
    if (status) return status;
    if (!server) return -1;
    uint32_t reply = mach_reply_port();
    if (!reply) {
        mach_port_deallocate(mach_task_self_, server);
        return -1;
    }

    // The local service copies the guest buffer before replying. The request
    // storage also fits a simple reply followed by its eight-byte Mach trailer.
    union { Request request; Reply reply; } message;
    message.request = (Request){
        {copy_send | (make_send_once << 8), sizeof(Request), server, reply, 0, IUWP_PRESENT_FRAME},
        {0, 1}, (uintptr_t)bgra, width, height, stride, IUWP_BGRA_PREMULTIPLIED
    };
    status = mach_msg(&message, send_msg | receive_msg | receive_timeout, sizeof(Request),
                      sizeof message, reply, 1000, 0);
    if (!status) {
        const Header *h = &message.reply.header;
        if (h->id != IUWP_PRESENT_FRAME + 100 || h->size != sizeof(Reply) ||
            h->remote || h->local != reply || (h->bits & 0x80000000u) ||
            message.reply.ndr[0] || message.reply.ndr[1] != 1) status = -1;
        else status = message.reply.result;
    }
    int release = mach_port_mod_refs(mach_task_self_, reply, receive_right, -1);
    int deallocate = mach_port_deallocate(mach_task_self_, server);
    if (status) return status;
    return release ? release : deallocate;
}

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
// MIG packs the event at byte 36 rather than its native eight-byte alignment.
#pragma pack(push, 4)
typedef struct { Reply base; IuwpPointer event; } PointerReply;
typedef struct { Reply base; IuwpInput event; } InputReply;
typedef struct { Reply base; uint32_t value; } WordReply;
typedef struct { Header header; uint32_t ndr[2]; IuwpImeCaret caret; } CaretRequest;
typedef struct {
    Header header;
    uint32_t ndr[2];
    uint64_t address;
    uint32_t units;
} TextRequest;
typedef struct {
    Header header;
    uint32_t ndr[2];
    uint64_t types, path;
    uint32_t length, capacity;
} DocumentRequest;
#pragma pack(pop)
typedef struct { Request base; IuwpList list; } ListRequest;
_Static_assert(sizeof(ListRequest) == 72 && offsetof(ListRequest, list) == 56, "list ABI");
typedef struct { ListRequest base; uint64_t edges; } EdgeRequest;
_Static_assert(sizeof(EdgeRequest) == 80 && offsetof(EdgeRequest, edges) == 72, "list edge ABI");
typedef struct { EdgeRequest base; uint64_t scene; } SceneRequest;
_Static_assert(sizeof(SceneRequest) == 88, "retained windows ABI");
typedef union {
    SceneRequest scene;
    EdgeRequest edges;
    ListRequest list;
    Request request;
    Reply reply;
    PointerReply pointer;
    InputReply input;
    TextRequest text;
    DocumentRequest document;
    WordReply word;
    CaretRequest caret;
    unsigned char receive[sizeof(InputReply) + 8]; // Include the default Mach trailer.
} Message;
_Static_assert(sizeof(Header) == 24 && sizeof(Request) == 56 && offsetof(Request, address) == 32 &&
               offsetof(Request, width) == 40 && offsetof(Request, format) == 52, "display request ABI");
_Static_assert(sizeof(Reply) == 36 && offsetof(Reply, result) == 32, "display reply ABI");
_Static_assert(sizeof(CaretRequest) == 48 && offsetof(CaretRequest, caret) == 32, "IME caret ABI");
_Static_assert(sizeof(DocumentRequest) == 56 && offsetof(DocumentRequest, capacity) == 52, "picker ABI");
_Static_assert(sizeof(TextRequest) == 44 && offsetof(TextRequest, units) == 40 &&
               sizeof(WordReply) == 40, "clipboard ABI");
_Static_assert(sizeof(IuwpInput) == 160 && offsetof(IuwpInput, text) == 32 &&
               sizeof(InputReply) == 196 && offsetof(InputReply, event) == 36, "input reply ABI");
_Static_assert(sizeof(IuwpPointer) == 24 && offsetof(IuwpPointer, time_ns) == 16 &&
               sizeof(PointerReply) == 60 && offsetof(PointerReply, event) == 36, "pointer reply ABI");

enum {
    copy_send = 19, make_send_once = 21, receive_right = 1,
    send_msg = 1, receive_msg = 2, receive_timeout = 0x100
};

static int exchange(Message *message, uint32_t id, uint32_t send_size, uint32_t reply_size) {
    if (!bootstrap_port || !mach_task_self_) return -1;
    // The host reserves this kernel service for the lifetime of the task.
    // Retain one send right across COPY_SENDs, including idle input polls.
    // Leave failures uncached and release any competing first lookup.
    static uint32_t display;
    uint32_t server = __atomic_load_n(&display, __ATOMIC_ACQUIRE);
    if (!server) {
        int lookup = bootstrap_look_up(bootstrap_port, IUWP_DISPLAY_SERVICE, &server);
        if (lookup) return lookup;
        if (!server) return -1;
        uint32_t expected = 0;
        if (!__atomic_compare_exchange_n(&display, &expected, server, 0,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            mach_port_deallocate(mach_task_self_, server);
            server = expected;
        }
    }
    // A late response must never be consumed by a later request.
    uint32_t reply = mach_reply_port();
    if (!reply) return -1;

    message->request.header = (Header){copy_send | (make_send_once << 8), send_size, server, reply, 0, id};
    int status = mach_msg(message, send_msg | receive_msg | receive_timeout, send_size,
                          sizeof *message, reply, 1000, 0);
    if (!status) {
        const Header *h = &message->reply.header;
        if (h->id != id + 100 || h->size < sizeof(Reply) ||
            h->remote || h->local != reply || (h->bits & 0x80000000u) ||
            message->reply.ndr[0] || message->reply.ndr[1] != 1 ||
            h->size != (message->reply.result ? sizeof(Reply) : reply_size)) status = -1;
        else status = message->reply.result;
    }
    int release = mach_port_mod_refs(mach_task_self_, reply, receive_right, -1);
    return status ? status : release;
}

int iuwp_submit_frame(const void *bgra, unsigned width, unsigned height, unsigned stride) {
    if (!bgra || !width || !height || width > stride / 4) return -1;
    Message message;
    message.request = (Request){{0}, {0, 1}, (uintptr_t)bgra, width, height, stride, IUWP_BGRA_PREMULTIPLIED};
    return exchange(&message, IUWP_PRESENT_FRAME, sizeof(Request), sizeof(Reply));
}

int iuwp_submit_layers(const void *bgra, unsigned width, unsigned height, unsigned count) {
    Message message;
    message.request = (Request){{0}, {0, 1}, (uintptr_t)bgra, width, height, count, IUWP_BGRA_PREMULTIPLIED};
    return exchange(&message, IUWP_PRESENT_LAYERS, sizeof(Request), sizeof(Reply));
}

int iuwp_submit_list(const void *bgra, unsigned width, unsigned height, unsigned count, IuwpList list) {
    Message message;
    message.list = (ListRequest){{{0}, {0, 1}, (uintptr_t)bgra, width, height, count, IUWP_BGRA_PREMULTIPLIED}, list};
    return exchange(&message, IUWP_PRESENT_LIST, sizeof(ListRequest), sizeof(Reply));
}

int iuwp_submit_list_edges(const void *bgra, unsigned width, unsigned height, unsigned count,
                           IuwpList list, const void *edges) {
    Message message;
    Request frame = {{0}, {0, 1}, (uintptr_t)bgra, width, height, count, IUWP_BGRA_PREMULTIPLIED};
    message.edges = (EdgeRequest){{frame, list}, (uintptr_t)edges};
    return exchange(&message, IUWP_PRESENT_LIST_EDGES, sizeof(EdgeRequest), sizeof(Reply));
}

static int submit_scene(const void *bgra, IuwpList list, const void *pixels,
                        const IuwpRetainedScene *scene, unsigned id) {
    Message message;
    Request frame = {{0}, {0, 1}, (uintptr_t)bgra, scene->scene.width,
                     scene->scene.height, scene->scene.count, IUWP_BGRA_PREMULTIPLIED};
    message.scene = (SceneRequest){{{frame, list}, (uintptr_t)pixels}, (uintptr_t)scene};
    return exchange(&message, id, sizeof(SceneRequest), sizeof(Reply));
}

int iuwp_submit_retained(const void *bgra, IuwpList list, const void *edges,
                         const IuwpRetainedScene *scene) {
    return submit_scene(bgra, list, edges, scene, IUWP_PRESENT_RETAINED);
}

int iuwp_submit_subtree(const void *bgra, IuwpList list, const void *texture,
                        const IuwpRetainedScene *scene) {
    return submit_scene(bgra, list, texture, scene, IUWP_PRESENT_SUBTREE);
}

int iuwp_stage_ime_caret(IuwpImeCaret caret) {
    Message message;
    message.caret = (CaretRequest){{0}, {0, 1}, caret};
    return exchange(&message, IUWP_STAGE_IME_CARET, sizeof(CaretRequest), sizeof(Reply));
}

static int valid_pointer(IuwpPointer value) {
    return value.phase <= IUWP_POINTER_CANCEL &&
           value.x >= 0 && value.x <= 1 && value.y >= 0 && value.y <= 1;
}

int iuwp_poll_pointer(IuwpPointer *event) {
    Message message;
    if (!event || exchange(&message, IUWP_POLL_POINTER, sizeof(Header), sizeof(PointerReply))) return -1;
    IuwpPointer value = message.pointer.event;
    if (!value.phase) return 0;
    if (!valid_pointer(value)) return -1;
    *event = value;
    return 1;
}

int iuwp_poll_input(IuwpInput *event) {
    Message message;
    if (!event || exchange(&message, IUWP_POLL_INPUT, sizeof(Header), sizeof(InputReply))) return -1;
    IuwpInput value = message.input.event;
    if (!value.key && !value.pointer.phase) return 0;
    if (value.key > IUWP_INPUT_DOCUMENT_DROP ||
        (value.key == IUWP_KEY_WHEEL && !(value.wheel >= -1 && value.wheel <= 1)) || (value.key && value.pointer.phase) ||
        !valid_pointer(value.pointer) || value.length > sizeof(value.text) / sizeof(value.text[0]) ||
        ((value.key == IUWP_KEY_TEXT) != (value.length != 0))) return -1;
    *event = value;
    return 1;
}

static int input_waiting(uint32_t id) {
    Message message;
    if (exchange(&message, id, sizeof(Header), sizeof(WordReply))) return -1;
    return message.word.value <= 1 ? (int)message.word.value : -1;
}

int iuwp_input_waiting(void) { return input_waiting(IUWP_INPUT_WAITING); }
int iuwp_wheel_waiting(void) { return input_waiting(IUWP_WHEEL_WAITING); }

int iuwp_poll_background(void) {
    Message message;
    if (exchange(&message, IUWP_POLL_BACKGROUND, sizeof(Header), sizeof(WordReply))) return -1;
    return message.word.value <= 1 ? (int)message.word.value : -1;
}

int iuwp_copy_text(const uint16_t *text, uint32_t length) {
    if (!text || !length || length > IUWP_CLIPBOARD_UNITS) return -1;
    Message message;
    message.text = (TextRequest){{0}, {0, 1}, (uintptr_t)text, length};
    return exchange(&message, IUWP_COPY_TEXT, sizeof(TextRequest), sizeof(Reply));
}

int iuwp_paste_text(uint16_t *text, uint32_t capacity) {
    if (!text || !capacity || capacity > IUWP_CLIPBOARD_UNITS) return -1;
    Message message;
    message.text = (TextRequest){{0}, {0, 1}, (uintptr_t)text, capacity};
    if (exchange(&message, IUWP_PASTE_TEXT, sizeof(TextRequest), sizeof(WordReply))) return -1;
    uint32_t n = message.word.value;
    return n && n <= capacity ? (int)n : -1;
}

static int pick_file(uint32_t id, const char *extensions, void *path, uint32_t capacity) {
    _Bool multiple = id == IUWP_PICK_DOCUMENTS || id == IUWP_TAKE_DOCUMENT_DROP;
    if (!extensions || !path ||
        capacity != (multiple ? sizeof(IuwpDocuments) : IUWP_DOCUMENT_PATH)) return -1;
    uint32_t length = 0;
    while (length < IUWP_DOCUMENT_TYPES && extensions[length]) ++length;
    if (length == IUWP_DOCUMENT_TYPES) return -1;
    Message message;
    message.document = (DocumentRequest){{0}, {0, 1}, id == IUWP_TAKE_DOCUMENT_DROP ? 0 : (uintptr_t)extensions,
                                          (uintptr_t)path, length, capacity};
    if (exchange(&message, id, sizeof(DocumentRequest), sizeof(WordReply))) return -1;
    uint32_t n = message.word.value;
    if (multiple) return n <= IUWP_DOCUMENT_COUNT ? (int)n : -1;
    return n < capacity && !((char *)path)[n] ? (int)n : -1;
}

int iuwp_pick_document(const char *extensions, char *path, uint32_t capacity) {
    return pick_file(IUWP_PICK_DOCUMENT, extensions, path, capacity);
}

int iuwp_pick_documents(const char *extensions, IuwpDocuments *documents) {
    return pick_file(IUWP_PICK_DOCUMENTS, extensions, documents, sizeof *documents);
}

int iuwp_take_document_drop(IuwpDocuments *documents) {
    return pick_file(IUWP_TAKE_DOCUMENT_DROP, "", documents, sizeof *documents);
}

int iuwp_pick_photo(char *path, uint32_t capacity) {
    return pick_file(IUWP_PICK_PHOTO, IUWP_PHOTO_TYPES, path, capacity);
}

void iuwp_decline_document(void) {
    Message message;
    exchange(&message, IUWP_DECLINE_DOCUMENT, sizeof(Header), sizeof(Reply));
}

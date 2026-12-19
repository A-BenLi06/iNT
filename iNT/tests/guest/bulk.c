#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum { directory = 0x100000, extended = 0x20, ebadf = 9, efault = 14, enotdir = 20, erange = 34 };
// XNU attr.h: RETURNED_ATTRS, NAME, OBJTYPE. The name offset is relative
// to its attrreference, and the record length includes 8-byte padding.
static const unsigned request[] = {5, 0x80000009u, 0, 0, 0, 0};
typedef struct {
    unsigned length, common, volume, directory, file, fork;
    int offset;
    unsigned bytes, type;
    char name[];
} Record;
_Static_assert(sizeof(Record) == 36, "Darwin bulk attribute layout");
static word buffer[16];

static long list(int fd, word capacity) {
    return call(461, fd, (word)request, (word)buffer, capacity, extended, 0);
}
static long close_fd(int fd) { return call(6, fd, 0, 0, 0, 0, 0); }

// Return a distinct bit per filename, independent of enumeration order.
static unsigned entry(const Record *r, word capacity) {
    if (capacity < sizeof *r || r->length > capacity || (r->length & 7) ||
        r->length < sizeof *r || r->common != request[1] || r->type != 1 ||
        r->volume || r->directory || r->file || r->fork || r->offset != 12 ||
        !r->bytes || r->bytes > r->length - sizeof *r || r->name[r->bytes - 1]) return 0;
    if (r->bytes == 2 && r->name[0] == 'a') return 1;
    if (r->bytes != sizeof("第二")) return 0;
    for (unsigned i = 0; i < r->bytes; ++i) if (r->name[i] != "第二"[i]) return 0;
    return 2;
}

int main(void) {
    static const char path[] = "/Data/Store";
    CHECK(call(136, (word)path, 0700, 0, 0, 0, 0) == 0);
    int dir = call(5, (word)path, directory, 0, 0, 0, 0);
    CHECK(dir >= 3);
    const char *names[] = {"a", "第二"};
    for (int i = 0; i < 2; ++i) {
        int file = call(463, dir, (word)names[i], 0xa02, 0600, 0, 0);
        CHECK(file >= 3 && list(file, sizeof buffer) == -enotdir && close_fd(file) == 0);
    }
    int copy = call(41, dir, 0, 0, 0, 0, 0);
    CHECK(copy >= 3 && copy != dir);
    CHECK(list(-1, sizeof buffer) == -ebadf);
    CHECK(call(461, dir, (word)request, 0, sizeof buffer, extended, 0) == -efault);
    CHECK(list(dir, sizeof(Record)) == -erange);

    // Both records fit separately, so the second must remain pending for
    // the duplicate descriptor. Dot entries must never reach the guest.
    const Record *first = (const Record *)buffer;
    CHECK(list(dir, 48) == 1);
    unsigned seen = entry(first, 48);
    CHECK(seen && list(copy, 48) == 1 && (seen | entry(first, 48)) == 3);
    CHECK(list(dir, sizeof buffer) == 0 && list(copy, sizeof buffer) == 0);
    CHECK(call(199, copy, 0, 0, 0, 0, 0) == 0);
    CHECK(list(dir, sizeof buffer) == 2);
    seen = entry(first, sizeof buffer);
    CHECK(seen);
    const Record *second = (const Record *)((const char *)buffer + first->length);
    CHECK((seen | entry(second, sizeof buffer - first->length)) == 3);
    CHECK(list(copy, sizeof buffer) == 0 && close_fd(copy) == 0);
    CHECK(list(copy, sizeof buffer) == -ebadf);
    for (int i = 0; i < 2; ++i) CHECK(call(472, dir, (word)names[i], 0, 0, 0, 0) == 0);
    CHECK(close_fd(dir) == 0 && call(137, (word)path, 0, 0, 0, 0, 0) == 0);
    static const char ok[] = "bulk ok\n";
    CHECK(output(1, ok, sizeof ok - 1) == sizeof ok - 1);
    return 0;
}

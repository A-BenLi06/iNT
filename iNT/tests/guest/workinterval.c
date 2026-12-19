#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

// XNU bsd/sys/work_interval.h and bsd/kern/sys_work_interval.c
enum {
    destroy = 2, notify = 3, create2 = 4, ca_client = 0x30000000,
    instance_start = 6, instance_update = 7, instance_finish = 8,
    efault = 14, einval = 22, ealready = 37
};
struct params { word id; unsigned port, flags; };
struct notification {
    word start, finish, deadline, next_start;
    unsigned flags, create_flags;
};
_Static_assert(sizeof(struct params) == 16, "work_interval_create_params");
_Static_assert(sizeof(struct notification) == 40, "work_interval_notification");

// iOS 27.3 libsystem_kernel work_interval_instance_{alloc,start,update,finish}
static struct instance {
    word interval, id, start, finish, deadline, complexity;
    unsigned create_flags, reserved[11];
} frame = {.start = 10, .deadline = 18, .complexity = 1, .create_flags = ca_client};
_Static_assert(sizeof(frame) == 96, "work interval instance");
_Static_assert(__builtin_offsetof(struct instance, create_flags) == 48, "instance flags");

static const struct notification note = {10, 14, 18, 20, 0, ca_client};
static long interval(unsigned op, word id, const void *arg, word length) {
    return call(499, op, id, (word)arg, length, 0, 0);
}

static word main_port, main_id;
static volatile int worker_status = -1;

static int check_worker(word port) {
    CHECK(port && port != main_port && port == (word)call(-27, 0, 0, 0, 0, 0, 0));
    // The task cannot create a second CA_CLIENT interval. Only its creator
    // can submit notifications or release the existing interval.
    struct params second = {.flags = ca_client};
    CHECK(interval(create2, 0, &second, sizeof second) == -ealready);
    CHECK(interval(notify, main_id, &note, sizeof note) == -einval);
    CHECK(interval(instance_update, main_id, &frame, sizeof frame) == -einval);
    CHECK(interval(instance_finish, main_id, &frame, sizeof frame) == -einval);
    CHECK(interval(destroy, main_id, 0, 0) == -einval);
    return 0;
}

static void worker(word self, word port) {
    worker_status = self ? check_worker(port) : __LINE__;
    call(368, 4, 0, 0, 0, 0, 0);
    __builtin_trap();
}

int main(void) {
    static const struct params readonly = {.flags = ca_client};
    struct params params = {.flags = ca_client};
    CHECK(interval(create2, 1, &params, sizeof params) == -einval);
    CHECK(interval(create2, 0, 0, sizeof params) == -einval);
    CHECK(interval(create2, 0, &params, sizeof params - 1) == -einval);
    CHECK(interval(create2, 0, (void *)1, sizeof params) == -efault);
    // A failed copyout must not consume the task's interval.
    CHECK(interval(create2, 0, &readonly, sizeof readonly) == -efault);
    CHECK(interval(create2, 0, &params, sizeof params) == 0);
    CHECK(params.id && !params.port && params.flags == ca_client);
    main_id = params.id;
    CHECK(interval(create2, 0, &params, sizeof params) == -ealready);
    CHECK(interval(notify, 0, &note, sizeof note) == -einval);
    CHECK(interval(notify, main_id, 0, sizeof note) == -einval);
    CHECK(interval(notify, main_id, &note, sizeof note - 1) == -einval);
    CHECK(interval(notify, main_id, (void *)1, sizeof note) == -efault);
    CHECK(interval(destroy, 0, 0, 0) == -einval);
    CHECK(interval(destroy, main_id, &params, sizeof params) == -einval);

    frame.interval = main_id;
    CHECK(interval(instance_start, main_id, &frame, sizeof frame - 1) == -einval);
    CHECK(interval(instance_start, main_id, (void *)1, sizeof frame) == -efault);
    frame.interval ^= 1UL << 32;
    CHECK(interval(instance_start, main_id, &frame, sizeof frame) == -einval);
    frame.interval = main_id;
    CHECK(!frame.id && interval(instance_start, main_id, &frame, sizeof frame) == 0);
    CHECK(frame.id && frame.interval == main_id && frame.create_flags == ca_client);
    CHECK(frame.start == 10 && frame.deadline == 18 && frame.complexity == 1);

    static word registration[7] = {56, 0, 0, 64, 16}, config[3] = {2, 8, 16};
    main_port = call(-27, 0, 0, 0, 0, 0, 0);
    CHECK(call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) >= 0);
    CHECK(call(368, 0x400, (word)config, sizeof config, 0, 0, 0) == 0);
    CHECK(call(367, 0, 0, 0, 0, 0, 0) == 0);
    CHECK(call(368, 0x20, 0, 1, 0x8ff, 0, 0) == 0);
    if (worker_status) return worker_status;
    frame.deadline = 19;
    CHECK(interval(instance_update, main_id, &frame, sizeof frame) == 0);
    frame.finish = 14;
    CHECK(interval(instance_finish, main_id, &frame, sizeof frame) == 0);
    CHECK(interval(instance_finish, main_id, &frame, sizeof frame) == -einval);
    CHECK(interval(instance_update, main_id, &frame, sizeof frame) == -einval);

    // Destroying the interval also retires any unfinished instance.
    frame.id = frame.finish = 0;
    CHECK(interval(instance_start, main_id, &frame, sizeof frame) == 0 && frame.id);
    CHECK(interval(notify, main_id, &note, sizeof note) == 0);
    CHECK(interval(destroy, main_id, 0, 0) == 0);
    CHECK(interval(destroy, main_id, 0, 0) == -einval);

    params.id = 0;
    CHECK(interval(create2, 0, &params, sizeof params) == 0);
    CHECK(params.id && params.id != main_id);
    CHECK(interval(notify, main_id, &note, sizeof note) == -einval);
    CHECK(interval(destroy, main_id, 0, 0) == -einval);
    frame.interval = params.id;
    CHECK(interval(instance_update, params.id, &frame, sizeof frame) == -einval);
    CHECK(interval(notify, params.id, &note, sizeof note) == 0);
    CHECK(interval(destroy, params.id, 0, 0) == 0);
    return 0;
}

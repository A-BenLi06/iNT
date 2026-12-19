// Submit two frames through libSystem, then verify rejected submissions leave the last frame intact.
#include "../../src/guest/present.h"
#include <stdint.h>

static int submit_subtree(uint32_t rows[2][480][320], uint32_t edges[42][320], IuwpList list, unsigned n) {
    // One scroll layer consists of 18 rows above the viewport, 360 visible
    // rows and 24 below. The two windows remain separate retained textures.
    static uint32_t texture[402][320];
    static IuwpRetainedScene scene = {.scene = {320, 480, 2, IW_SCENE_READBACK, 1}};
    if (!n) {
        for (unsigned y = 0; y < 402; ++y) {
            const uint32_t *source = y < 18 ? edges[y] : y < 378 ? rows[0][42+y] : edges[y-360];
            for (unsigned x = 0; x < 320; ++x) texture[y][x] = source[x];
        }
        for (unsigned i = 0; i < 2; ++i)
            scene.draws[i] = (IWLayerDraw){.kind = IW_SCENE_TEXTURE, .texture = i + 1,
                .dst = {0, 0, 320, 480}, .clip = {0, 0, 320, 480}, .uv = {0, 0, 1, 1}, .opacity = 1};
    }
    // After the overlay disappears, an inconsistent visible pixel must
    // prevent reattachment. The original packed edge path can still scroll.
    if (n == 2) texture[120][160] = 0xff000000;
    scene.scene.frame = n + 1;
    scene.base = n;
    scene.changed = n ? 2 : 3;
    return iuwp_submit_subtree(rows, list, texture, &scene);
}

int main(int argc, char **argv) {
    // Little-endian BGRA8. Each row of the second frame has a padding word
    // that must be absent from the tightly packed, top-down bitmap.
    static const uint32_t first[] = {0xff000000, 0xffffffff};
    static const uint32_t last[][4] = {
        {0xffff0000, 0xff00ff00, 0xff0000ff, 0xdeadbeef},
        {0x80402010, 0xff123456, 0x00000000, 0xcafef00d}
    };
    if (argc > 1 && argv[1][0] == 'v') {
        // A red row between fixed blue bars. The second submission places
        // an overlay on top of the list, disabling speculative scrolling.
        static uint32_t rows[2][480][320];
        if (argc > 2 && argv[2][0] == 's') {
            // Scroll 20 rows in each direction, then send a stale offset.
            // A small patch inside the translated area also changes.
            for (unsigned n = 0; n < 5; ++n) {
                unsigned offset = n >= 3 ? 10 + (n - 3) * 20 : (n & 1) * 20;
                for (unsigned y = 0; y < 480; ++y)
                    for (unsigned x = 0; x < 320; ++x)
                        rows[0][y][x] = y < 60 || y >= 420 ? 0xff0000ff :
                            n == 1 && y >= 190 && y < 200 && x >= 150 && x < 160 ? 0xffff0000 :
                            ((y / 20 + n) & 1) ? 0xff00ff00 : 0xffffffff;
                // Like a collapsing title, the remaining room below changes
                // by less than the content moves.
                if (iuwp_submit_list(rows, 320, 480, 1, (IuwpList){60,420,60-offset/2,offset})) return 43;
                // Finish with an exact 20-row move during a held pan. No
                // offscreen pixels are supplied with the new visible frame.
                unsigned phase = n == 3 ? IUWP_POINTER_MOVE :
                                 n == 4 ? IUWP_POINTER_CANCEL : IUWP_POINTER_UP;
                IuwpPointer p;
                int status;
                do {
                    status = iuwp_poll_pointer(&p);
                    if (status < 0) return 44;
                } while (!status || p.phase != phase);
                if (n == 4) return 0;
            }
        }
        for (unsigned y = 0; y < 480; ++y)
            for (unsigned x = 0; x < 320; ++x)
                rows[0][y][x] = y < 60 || y >= 420 ? 0xff0000ff :
                    y >= 240 && y < 256 ? 0xffff0000 : 0xffffffff;
        static uint32_t edges[42][320];
        for (unsigned y = 0; y < 42; ++y)
            for (unsigned x = 0; x < 320; ++x)
                edges[y][x] = y < 18 ? 0x80008000 : y < 30 ? 0xffff00ff : 0xff00ffff;
        IuwpList list = {60,420,24,18};
        if (iuwp_submit_list_edges(rows, 320, 480, 2, list, 0) != 1 ||
            iuwp_submit_list_edges(rows, 320, 480, 2, list, (void *)(UINTPTR_MAX - 8)) != 1 ||
            iuwp_submit_list_edges(rows, 320, 480, 2, (IuwpList){0,480,20,10}, edges) != 4)
            return 40;
        int subtree = argc > 2 && argv[2][0] == 't';
        for (unsigned n = 0; n < (subtree ? 3u : 2u); ++n) {
            if (n) {
                // Widely separated changes in one transparent layer.
                for (unsigned y = 75; y < 85; ++y)
                    for (unsigned x = 35; x < 45; ++x) rows[1][y][x] = n == 1 ? 0xffffff00 : 0;
                for (unsigned y = 295; y < 305; ++y)
                    for (unsigned x = 155; x < 165; ++x) rows[1][y][x] = n == 1 ? 0xff00ff00 : 0;
            }
            if (subtree) {
                if (submit_subtree(rows, edges, list, n)) return 52;
            } else if (n ? iuwp_submit_list(rows, 320, 480, 2, list)
                         : iuwp_submit_list_edges(rows, 320, 480, 2, list, edges)) return 38;
            IuwpPointer p;
            int status;
            do {
                status = iuwp_poll_pointer(&p);
                if (status < 0) return 39;
                if (!subtree && argc > 2 && status && p.phase == IUWP_POINTER_MOVE) {
                    // A single half-size live pan frame with a new row position.
                    // Later movement must preview relative to this sample.
                    static uint32_t live[240][160];
                    for (unsigned y = 0; y < 240; ++y)
                        for (unsigned x = 0; x < 160; ++x)
                            live[y][x] = y < 30 || y >= 210 ? 0xff0000ff :
                                y >= 100 && y < 108 ? 0xffff0000 : 0xffffffff;
                    if (iuwp_submit_list(live, 160, 240, 1, (IuwpList){30,210,12,9})) return 41;
                    do {
                        status = iuwp_poll_pointer(&p);
                        if (status < 0) return 42;
                    } while (!status || p.phase != IUWP_POINTER_CANCEL);
                    return 0;
                }
            } while (!status || p.phase != (n == 2 ? IUWP_POINTER_CANCEL : IUWP_POINTER_UP));
        }
        return 0;
    }
    if (argc > 1 && argv[1][0] == 'r') {
        static uint32_t pixels[] = {0xff0000ff, 0x80402010, 0x80800000, 0, 0, 0x80008000};
        static IuwpRetainedScene scene = {.scene = {2, 1, 3, IW_SCENE_READBACK, 1}, .changed = 7};
        for (unsigned i = 0; i < 3; ++i)
            scene.draws[i] = (IWLayerDraw){.kind = IW_SCENE_TEXTURE, .texture = i + 1,
                .dst = {0, 0, 2, 1}, .clip = {0, 0, 2, 1}, .uv = {0, 0, 1, 1}, .opacity = 1};
        IuwpList noList = {0};
        scene.changed = 4;
        if (iuwp_submit_retained(pixels, noList, 0, &scene) != 4) return 45;
        scene.changed = 7;
        if (iuwp_submit_retained(pixels, noList, 0, &scene)) return 46;
        scene.scene.frame = 2;
        scene.base = 9;
        if (iuwp_submit_retained(pixels, noList, 0, &scene) != 4) return 47;
        scene.base = 1;
        scene.draws[0].texture = 2;
        if (iuwp_submit_retained(pixels, noList, 0, &scene) != 4) return 48;
        scene.draws[0].texture = 1;
        scene.changed = UINT64_C(1) << 63;
        if (iuwp_submit_retained(pixels, noList, 0, &scene) != 4) return 49;
        if (argc > 2) {
            IuwpPointer p;
            int status;
            do {
                status = iuwp_poll_pointer(&p);
                if (status < 0) return 50;
            } while (!status || p.phase != IUWP_POINTER_UP);
        }
        // Poison the first two supplied textures. The approved base must
        // restore them so this texture-only update exposes the same pixels.
        pixels[0] = pixels[1] = pixels[2] = pixels[3] = 0xffffffff;
        pixels[5] = 0;
        scene.changed = 4;
        return iuwp_submit_retained(pixels, noList, 0, &scene) ? 51 : 0;
    }
    if (argc > 1 && argv[1][0] == 'l') {
        static uint32_t layers[] = {0xff0000ff, 0x80402010, 0x80800000, 0, 0, 0x80008000};
        if (iuwp_submit_layers(layers, 2, 1, 3)) return 33;
        if (iuwp_submit_layers(layers, 2, 1, 0) != 4 ||
            iuwp_submit_layers(layers, 2, 1, IUWP_MAX_LAYERS + 1) != 4 ||
            iuwp_submit_layers(layers, 4096, 4096, 2) != 4 ||
            iuwp_submit_layers((void *)(UINTPTR_MAX - 8), 2, 1, 2) != 1) return 34;
        if (iuwp_submit_list(layers, 2, 1, 3, (IuwpList){1, 1, 1, 0}) != 4 ||
            iuwp_submit_list(layers, 2, 1, 3, (IuwpList){0, 2, 1, 0}) != 4 ||
            iuwp_submit_list(layers, 2, 1, 3, (IuwpList){0, 1, UINT32_MAX, 0}) != 4 ||
            iuwp_submit_list(layers, 2, 1, 3, (IuwpList){0, 1, 0, 2}) != 4) return 37;
        if (argc > 2) {
            // Wait for the desktop to consume the stack before clearing
            // just its last texel. The lower layers must remain intact.
            IuwpPointer p;
            int status;
            do {
                status = iuwp_poll_pointer(&p);
                if (status < 0) return 35;
            } while (!status || p.phase != IUWP_POINTER_UP);
            layers[5] = 0;
            if (iuwp_submit_layers(layers, 2, 1, 3)) return 36;
        }
        return 0;
    }
    if (iuwp_submit_frame(first, 2, 1, sizeof first)) return 1;
    if (iuwp_submit_frame(last, 3, 2, sizeof last[0])) return 2;

    if (argc == 2 && argv[1][0] == 's') {
        IuwpPointer p;
        if (iuwp_poll_pointer(&p) != 1 || p.phase != IUWP_POINTER_DOWN ||
            p.x != .25f || p.y != .75f || !p.time_ns) return 26;
        uint32_t finger = p.id;
        uint64_t start = p.time_ns;
        // A partial presentation must not advance to the next tap.
        for (unsigned i = 0; i < IUWP_MOVE_HISTORY; ++i) {
            IuwpPointer prev = p;
            if (iuwp_poll_pointer(&p) != 1 || p.phase != IUWP_POINTER_MOVE || p.id != finger ||
                p.x <= prev.x || p.y >= prev.y || p.time_ns <= prev.time_ns) return 27;
            if (iuwp_submit_frame(first, 2, 1, sizeof first)) return 28;
        }
        if (iuwp_poll_pointer(&p) != 1 || p.phase != IUWP_POINTER_UP || p.id != finger ||
            p.x != .75f || p.y != .25f || p.time_ns - start != 350000000 ||
            iuwp_poll_pointer(&p) != 0) return 29;
        if (iuwp_submit_frame(first, 2, 1, sizeof first)) return 30;
        if (iuwp_poll_pointer(&p) != 1 || p.phase != IUWP_POINTER_DOWN || p.x != .5f ||
            p.time_ns <= start + 350000000 || iuwp_poll_pointer(&p) != 1 ||
            p.phase != IUWP_POINTER_UP || iuwp_poll_pointer(&p) != 0) return 31;
        return iuwp_submit_frame(last, 3, 2, sizeof last[0]) ? 32 : 0;
    }

    if (!iuwp_submit_frame(0, 1, 1, 4)) return 3;
    if (!iuwp_submit_frame(last, 0, 2, 16) || !iuwp_submit_frame(last, 3, 0, 16)) return 4;
    if (!iuwp_submit_frame(last, 3, 2, 11)) return 5;
    if (!iuwp_submit_frame(last, UINT32_MAX / 4 + 2, 1, 4)) return 6;

    // Distinguish invalid addresses from geometry errors, which must be
    // caught by the service before it attempts to read the guest buffer.
    enum { invalid_address = 1, invalid_argument = 4 };
    if (iuwp_submit_frame((const void *)1, 1, 1, 4) != invalid_address) return 7;
    if (iuwp_submit_frame((const void *)(UINTPTR_MAX - 7), 1, 2, 8) != invalid_address) return 8;
    if (iuwp_submit_frame(last, 1, UINT32_MAX, 4) != invalid_argument) return 9;
    if (iuwp_submit_frame(last, 16385, 1, 16385 * 4) != invalid_argument) return 10;
    if (iuwp_submit_frame(last, 1, 16385, 4) != invalid_argument) return 11;
    if (iuwp_submit_frame(last, 4096, 4097, 4096 * 4) != invalid_argument) return 12;

    // A null output pointer must not consume the first queued event.
    if (iuwp_poll_pointer(0) != -1) return 13;
    IuwpPointer down, up;
    if (argc > 1) {
        if (iuwp_poll_pointer(&down) != 1 || down.phase != IUWP_POINTER_DOWN ||
            down.x != .25f || down.y != .75f || !down.time_ns) return 14;
        if (iuwp_poll_pointer(&up) != 1 || up.phase != IUWP_POINTER_UP ||
            up.x != .25f || up.y != .75f || up.id != down.id || up.time_ns < down.time_ns) return 15;
    }
    if (iuwp_poll_pointer(&down) != 0) return 16;
    if (argc > 2) {
        // Two frames arrived before we drained the first tap. There must
        // be no second tap until the following presentation.
        if (argc > 3) {
            // Two extra frames must not produce any input.
            for (int i = 0; i < 2; ++i) {
                if (iuwp_submit_frame(first, 2, 1, sizeof first) || iuwp_poll_pointer(&down)) return 25;
            }
        }
        if (iuwp_submit_frame(first, 2, 1, sizeof first)) return 21;
        if (iuwp_poll_pointer(&down) != 1 || down.phase != IUWP_POINTER_DOWN ||
            down.x != .75f || down.y != .25f) return 22;
        if (iuwp_poll_pointer(&up) != 1 || up.phase != IUWP_POINTER_UP ||
            up.x != .75f || up.y != .25f || up.id != down.id || up.time_ns < down.time_ns) return 23;
        if (iuwp_poll_pointer(&down) || iuwp_submit_frame(last, 3, 2, sizeof last[0])) return 24;
    }
    // No editing shortcut was delivered, so a direct transfer must fail.
    uint16_t text[] = {'x', 'y'};
    if (iuwp_copy_text(text, 2) != invalid_argument || iuwp_paste_text(text, 2) != -1) return 17;
    if (text[0] != 'x' || text[1] != 'y') return 18;
    if (iuwp_copy_text(text, 0) != -1 || iuwp_paste_text(text, IUWP_CLIPBOARD_UNITS + 1) != -1) return 19;
    char path[IUWP_DOCUMENT_PATH];
    if (iuwp_pick_document("txt", path, sizeof path) != -1 ||
        iuwp_pick_document(0, path, sizeof path) != -1 ||
        iuwp_pick_document("txt", path, 1) != -1) return 20;
    return 0;
}

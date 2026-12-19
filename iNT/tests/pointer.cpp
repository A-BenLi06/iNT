#define WINVER 0x0a00
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/windows/window_pointer.hpp"
#include "../src/windows/list_texture.hpp"
#include <limits>
#include <string>

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

static bool matches(const std::optional<IuwpInput>& event, uint32_t key, std::u16string_view text = {}) {
    if (!event || event->key != key || event->length != text.size()) return false;
    const auto& p = event->pointer;
    if (key && (p.phase || p.id || p.x || p.y || p.time_ns)) return false;
    return std::equal(text.begin(), text.end(), event->text) &&
        std::all_of(event->text + text.size(), std::end(event->text), [](uint16_t c) { return !c; });
}

int main() {
    using namespace iuwp;
    {
        // Four rows above the list, eight below. Composite the translucent
        // subtree over the gutter before accepting the independent visual.
        Frame frame{1, 120, std::vector<uint8_t>(480, 255), 1, {12, 108, 10, 4}};
        frame.listTexture.resize(108 * 4);
        frame.listTexture[3] = 255;
        frame.listTexture[100 * 4 + 3] = 128;
        auto good = frame;
        prepareListTexture(good, true, false);
        CHECK(good.listTexture.size() == 432 && good.listTexture[16] == 255);
        CHECK(good.edges.size() == 48 && !good.edges[0] && good.edges[16] == 127);
        CHECK(good.edgeBand(4).rows == 4 && good.edgeBand(-8).rows == 8);
        auto legacy = frame;
        prepareListTexture(legacy, false, false);
        CHECK(legacy.listTexture.empty() && legacy.edges == good.edges);
        auto sibling = frame;
        sibling.bgra[107 * 4] = 253;
        prepareListTexture(sibling, true, false);
        CHECK(sibling.listTexture.empty() && sibling.edges == good.edges);
        auto panel = frame;
        panel.layers = 2;
        panel.bgra.resize(960);
        panel.bgra[480 + 12 * 4 + 3] = 1;
        prepareListTexture(panel, true, false);
        CHECK(!panel.list.bottom && panel.listTexture.empty() && panel.edges.empty());
        frame.listTexture.pop_back();
        try {
            prepareListTexture(frame, true, false);
            CHECK(false);
        } catch (const std::runtime_error&) {}
    }
    {
        // A separator is fixed at y=107. The unoccluded subtree beneath
        // it must become the first offscreen row, not get discarded.
        Frame list{2, 120, std::vector<uint8_t>(960, 255), 1, {12, 108, 10, 10}};
        list.listTexture.resize(112 * 8, 255);
        list.bgra[12 * 8] = 254;
        list.bgra[107 * 8] = list.bgra[107 * 8 + 4] = 100;
        list.listTexture[103 * 8] = 73;
        list.listTexture[8] = 11;
        prepareListTexture(list, true, false);
        CHECK(list.list.bottom == 107 && list.listTexture.size() == 109 * 8);
        CHECK(list.edges.size() == 14 * 8 && list.edges.front() == 11 && list.edges[7 * 8] == 73);
        CHECK(!std::memcmp(list.listTexture.data() + 7 * 8, list.bgra.data() + 12 * 8, 95 * 8));
    }
    {
        ComposedPan pan;
        Frame list{1, 120, std::vector<uint8_t>(480), 1, {12, 108, 20, 16}};
        list.retainedFrame = 7;
        pan.painted(1, list, -5, true);
        CHECK(!pan.frameFor(1)); // no edge texture
        list.edges.resize(16 * 4);
        pan.painted(1, list, -5, true);
        CHECK(pan.frameFor(1) == 7 && !pan.frameFor(2));
        pan.painted(1, list, 9, true);
        CHECK(!pan.frameFor(1)); // outside the eight cached rows
        pan.painted(1, list, 5, false);
        CHECK(!pan.frameFor(1)); // bitmap fallback
        list.recoveredRows = 8;
        pan.painted(1, list, 5, true);
        CHECK(!pan.frameFor(1)); // borrowed from a different generation
        list.recoveredRows = 0;
        pan.painted(2, list, 5, true);
        CHECK(pan.frameFor(2) == 7);
        pan.reset();
        CHECK(!pan.frameFor(2));
    }
    // Reversing a downward translation uncovers rows below the list.
    // Only four of the eight possible rows were visible in the old frame.
    {
        Frame old{1, 120, std::vector<uint8_t>(120 * 4), 1, {12, 108, 20, 16}};
        for (unsigned y = 12; y < 108; ++y) old.bgra[y * 4] = uint8_t(y);
        Frame next = old;
        next.list.down -= 4;
        std::copy_n(old.bgra.begin() + 12 * 4, 92 * 4, next.bgra.begin() + 16 * 4);
        auto changed = next;
        ++changed.bgra[48 * 4];
        changed.recoverListRows(old);
        CHECK(changed.edges.empty());
        next.recoverListRows(old);
        CHECK(next.edges.size() == 16 && next.edges.front() == 104 && next.edges[12] == 107);
        auto band = next.edgeBand(-7);
        CHECK(band.destination == 101 && band.source == 0 && band.rows == 4);
        CHECK(next.edgeBand(-2).rows == 2 && !next.edgeBand(3).rows);
        auto flat = old;
        std::fill(flat.bgra.begin(), flat.bgra.end(), 255);
        auto blank = flat;
        blank.list.down += 4;
        blank.recoverListRows(flat);
        CHECK(blank.edges.empty());
    }

    // A portrait frame in a wide client has 150 logical units on each side.
    auto point = mapPointer(400, 200, 300, 600, 175, 100, false);
    CHECK(point && point->x == .25f && point->y == .5f);
    CHECK(!mapPointer(400, 200, 300, 600, 149, 0, false));
    CHECK(!mapPointer(400, 200, 300, 600, 250, 100, false));
    CHECK(!mapPointer(200, 400, 600, 300, 100, 149, false));
    CHECK(!mapPointer(200, 400, 600, 300, 100, 250, false));
    CHECK(mapPointer(233, 600, 1170, 2532, 0, 300, false));
    CHECK(!mapPointer(233, 600, 1170, 2532, 233, 300, false));
    auto origin = mapPointer(200, 400, 600, 300, 0, 150, false);
    CHECK(origin && origin->x == 0 && origin->y == 0);
    auto edge = mapPointer(400, 200, 300, 600, -12, 250, true);
    CHECK(edge && edge->x == 0 && edge->y == 1);
    CHECK(!mapPointer(0, 100, 100, 100, 1, 2, true));
    CHECK(!mapPointer(200, 100, 100, 0, 1, 2, true));
    CHECK(!mapPointer(200, 100, 100, 100, 0, std::numeric_limits<double>::quiet_NaN(), true));

    // Window on a monitor to the left of the primary display.
    PointerQueue native;
    RECT rect{-300, 20, -100, 420};
    constexpr WORD primary = POINTER_MESSAGE_FLAG_PRIMARY | POINTER_MESSAGE_FLAG_INCONTACT |
                             POINTER_MESSAGE_FLAG_FIRSTBUTTON;
    auto message = [&](UINT msg, WORD id, WORD flags, int x, int y) {
        return windowPointer(native, rect, msg, MAKEWPARAM(id, flags), MAKELPARAM(x, y),
                             [](UINT32, UINT32*, POINTER_INFO*) { return false; });
    };
    CHECK(!message(WM_POINTERDOWN, 7, primary, -310, 220));
    CHECK(!message(WM_POINTERDOWN, 8, POINTER_MESSAGE_FLAG_FIRSTBUTTON, -200, 220));
    auto begin = message(WM_POINTERDOWN, 7, primary, -200, 220);
    CHECK(begin && begin->point.x == .5f && begin->point.y == .5f);
    CHECK(!message(WM_POINTERUP, 8, 0, -200, 220));
    CHECK(!message(WM_POINTERCAPTURECHANGED, 8, 0, 0, 0));
    CHECK(!native.push(IUWP_POINTER_UP, 1, *edge));
    auto readHistory = [](UINT32 id, UINT32* count, POINTER_INFO* data) {
        for (UINT32 i = 0; i < *count; ++i) {
            data[i] = {};
            data[i].pointerId = id;
            data[i].ptPixelLocation = {-200, LONG(120 + i)};
        }
        *count = 90; // Windows reports more samples than the buffer holds.
        return true;
    };
    auto moved = windowPointer(native, rect, WM_POINTERUPDATE, MAKEWPARAM(7, primary), 0, readHistory);
    CHECK(moved && moved->point.y == .25f);
    CHECK(native.poll()->phase == IUWP_POINTER_DOWN);
    for (int i : {63, 62, 1, 0}) {
        auto sample = native.poll();
        CHECK(sample && sample->phase == IUWP_POINTER_MOVE && sample->y == (100 + i) / 400.f);
    }
    CHECK(message(WM_POINTERCAPTURECHANGED, 7, 0, 0, 0));
    CHECK(native.poll()->phase == IUWP_POINTER_CANCEL && !native.contact());
    CHECK(!message(WM_POINTERUP, 7, 0, -200, 220));
    CHECK(message(WM_POINTERDOWN, 7, primary, -200, 220));
    CHECK(message(WM_POINTERUP, 7, POINTER_MESSAGE_FLAG_CANCELED, -200, 220));
    CHECK(native.poll()->phase == IUWP_POINTER_DOWN && native.poll()->phase == IUWP_POINTER_CANCEL);
    CHECK(message(WM_POINTERDOWN, 7, primary, -200, 220));
    auto end = message(WM_POINTERUP, 7, 0, -400, 500);
    CHECK(end && end->phase == IUWP_POINTER_UP && end->point.x == 0 && end->point.y == 1);

    PointerQueue touch;
    constexpr uint32_t finger = 0x10001;
    const PointerQueue::Sample press[] = {{*origin, 80'000'000}};
    const PointerQueue::Sample history[] = {
        {{.6f, .5f}, 0}, {{.5f, .5f}, 10'000'000}, {{.4f, .5f}, 20'000'000},
        {{.3f, .5f}, 30'000'000}, {{.2f, .5f}, 40'000'000}, {{.1f, .5f}, 50'000'000}};
    CHECK(!touch.pushHistory(IUWP_POINTER_DOWN, finger, history));
    CHECK(touch.pushHistory(IUWP_POINTER_DOWN, finger, press));
    CHECK(!touch.pushHistory(IUWP_POINTER_MOVE, finger + 1, history));
    CHECK(touch.pushHistory(IUWP_POINTER_MOVE, finger, history));
    CHECK(touch.push(IUWP_POINTER_CANCEL, finger));
    CHECK(touch.poll()->phase == IUWP_POINTER_DOWN);
    uint64_t start = 0;
    for (unsigned i : {1, 2, 5, 6}) {
        auto move = touch.poll();
        CHECK(move && move->id == finger && move->phase == IUWP_POINTER_MOVE);
        if (!start) start = move->time_ns;
        CHECK(move->x == i / 10.f && move->time_ns - start == (i - 1) * 10'000'000ull);
    }
    auto lost = touch.poll();
    CHECK(lost && lost->phase == IUWP_POINTER_CANCEL && lost->x == .6f && touch.empty());

    PointerQueue q;
    CHECK(!q.poll() && !q.contact());
    CHECK(!q.pushKey(IUWP_KEY_WHEEL) && !q.pushKey(IUWP_KEY_FORWARD_DELETE + 1));
    CHECK(q.pushKey(IUWP_KEY_SELECT_LEFT) && q.pushKey(IUWP_KEY_FORWARD_DELETE));
    CHECK(matches(q.pollInput(), IUWP_KEY_SELECT_LEFT));
    CHECK(matches(q.pollInput(), IUWP_KEY_FORWARD_DELETE));
    CHECK(!q.wheel(*point, 0) && !q.wheel(*point, std::numeric_limits<float>::infinity()));
    WheelBatch batch{};
    CHECK(q.wheel(*point, .125f, &batch));
    auto sequence = batch.sequence;
    CHECK(sequence && batch.delta == .125f);
    CHECK(q.wheel(*point, .25f, &batch) && batch.sequence == sequence && batch.delta == .375f);
    CHECK(q.pushKey(IUWP_KEY_DELETE));
    CHECK(q.wheel(*point, -2, &batch) && batch.sequence == sequence + 1 && batch.delta == -1);
    CHECK(q.wheel(*origin, 2, &batch) && batch.sequence == sequence + 2 && batch.delta == 1);
    auto wheel = q.pollInput();
    CHECK(wheel && wheel->key == IUWP_KEY_WHEEL && !wheel->pointer.phase && !wheel->length);
    CHECK(wheel->pointer.x == point->x && wheel->pointer.y == point->y && wheel->wheel == .375f);
    CHECK(matches(q.pollInput(), IUWP_KEY_DELETE));
    CHECK(q.pollInput()->wheel == -1 && q.pollInput()->wheel == 1 && q.empty());
    CHECK(q.wheel(*point, .25f, &batch) && batch.sequence == sequence + 3);
    CHECK(q.wheel(*point, -.25f, &batch) && batch.sequence == sequence + 3 && batch.delta == 0);
    CHECK(q.pollInput()->wheel == 0 && q.empty());
    CHECK(!q.push(IUWP_POINTER_MOVE, 1, *point));
    CHECK(q.push(IUWP_POINTER_DOWN, 1, *origin));
    CHECK(!q.wheel(*point, .25f));
    CHECK(!q.push(IUWP_POINTER_DOWN, 2, *origin));
    CHECK(!q.push(IUWP_POINTER_CANCEL, 2) && q.contact() == 1);
    for (unsigned i = 1; i <= 1000; ++i)
        CHECK(q.push(IUWP_POINTER_MOVE, 1, {i / 1000.f, .5f}));
    CHECK(q.push(IUWP_POINTER_UP, 1, *edge));
    CHECK(!q.contact() && !q.push(IUWP_POINTER_CANCEL, 1));
    auto down = q.poll();
    CHECK(down && down->phase == IUWP_POINTER_DOWN && down->id == 1);
    auto previous = down->time_ns;
    for (unsigned i : {1, 2, 999, 1000}) {
        auto move = q.poll();
        CHECK(move && move->phase == IUWP_POINTER_MOVE && move->id == 1);
        CHECK(move->x == i / 1000.f && move->y == .5f && move->time_ns > previous);
        previous = move->time_ns;
    }
    auto up = q.poll();
    CHECK(up && up->phase == IUWP_POINTER_UP && up->x == 0 && up->y == 1);
    CHECK(previous < up->time_ns && !q.poll());

    // Scripted gestures use the same history and never interleave with
    // an existing contact. Check timestamps even with no rendering delay.
    CHECK(q.swipe({0, 1}, {1, 0}) && !q.swipe(*origin, *point));
    down = q.poll();
    CHECK(down && down->time_ns > up->time_ns && down->phase == IUWP_POINTER_DOWN);
    previous = down->time_ns;
    float x = 0;
    for (int i = 0; i < 4; ++i) {
        auto move = q.poll();
        CHECK(move && move->phase == IUWP_POINTER_MOVE && move->id == down->id);
        CHECK(move->x > x && move->x < 1 && move->y == 1 - move->x && move->time_ns > previous);
        previous = move->time_ns;
        x = move->x;
    }
    up = q.poll();
    CHECK(up && up->phase == IUWP_POINTER_UP && up->x == 1 && up->y == 0);
    CHECK(up->time_ns - down->time_ns == 350000000 && previous < up->time_ns && !q.poll());
    CHECK(q.push(IUWP_POINTER_DOWN, 2, *point) && q.poll()->time_ns > up->time_ns);
    CHECK(!q.swipe(*origin, *point));
    CHECK(q.push(IUWP_POINTER_CANCEL, 2) && q.poll()->phase == IUWP_POINTER_CANCEL);

    // Fill the queue with complete taps. Free just enough space for another
    // press and its cancellation, then move before the consumer catches up.
    unsigned taps = 0;
    while (q.push(IUWP_POINTER_DOWN, taps, *origin)) {
        CHECK(q.push(IUWP_POINTER_UP, taps, *origin));
        CHECK(++taps < 1024);
    }
    CHECK(taps && !q.contact() && !q.wheel(*point, .25f));
    CHECK(q.poll() && q.poll());
    CHECK(q.push(IUWP_POINTER_DOWN, taps, *origin));
    CHECK(q.push(IUWP_POINTER_MOVE, taps, *point));
    CHECK(q.push(IUWP_POINTER_CANCEL, taps));
    CHECK(!q.push(IUWP_POINTER_UP, taps, *edge));
    for (unsigned id = 1; id < taps; ++id) {
        down = q.poll();
        up = q.poll();
        CHECK(down && down->phase == IUWP_POINTER_DOWN && down->id == id);
        CHECK(up && up->phase == IUWP_POINTER_UP && up->id == id);
    }
    down = q.poll();
    auto cancel = q.poll();
    CHECK(down && down->phase == IUWP_POINTER_DOWN && down->id == taps);
    CHECK(cancel && cancel->phase == IUWP_POINTER_CANCEL && cancel->id == taps);
    CHECK(cancel->x == point->x && cancel->y == point->y && !q.poll());

    // Adjacent input of one type may coalesce, never across a different type.
    CHECK(q.pushKey(IUWP_KEY_TEXT, u"中文"));
    CHECK(q.pushKey(IUWP_KEY_TEXT, u"\U0001f600"));
    CHECK(q.push(IUWP_POINTER_DOWN, 7, *origin));
    CHECK(q.push(IUWP_POINTER_MOVE, 7, *point));
    CHECK(q.pushKey(IUWP_KEY_DELETE));
    CHECK(q.push(IUWP_POINTER_MOVE, 7, *edge));
    CHECK(q.pushKey(IUWP_KEY_RETURN));
    CHECK(q.push(IUWP_POINTER_UP, 7, *edge));
    CHECK(q.pushKey(IUWP_KEY_ESCAPE));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"中文\U0001f600"));
    auto event = q.pollInput();
    CHECK(matches(event, 0) && event->pointer.phase == IUWP_POINTER_DOWN);
    event = q.pollInput();
    CHECK(matches(event, 0) && event->pointer.phase == IUWP_POINTER_MOVE && event->pointer.x == point->x);
    CHECK(matches(q.pollInput(), IUWP_KEY_DELETE));
    event = q.pollInput();
    CHECK(matches(event, 0) && event->pointer.phase == IUWP_POINTER_MOVE && event->pointer.x == edge->x);
    CHECK(matches(q.pollInput(), IUWP_KEY_RETURN));
    event = q.pollInput();
    CHECK(matches(event, 0) && event->pointer.phase == IUWP_POINTER_UP);
    CHECK(matches(q.pollInput(), IUWP_KEY_ESCAPE) && !q.pollInput());

    constexpr size_t limit = std::size(IuwpInput{}.text);
    std::u16string prefix(limit - 1, u'a'), block(limit, u'b');
    CHECK(q.pushKey(IUWP_KEY_TEXT, prefix));
    CHECK(!q.pushKey(0) && !q.pushKey(IUWP_KEY_TEXT) && !q.pushKey(IUWP_KEY_RETURN, u"x"));
    CHECK(!q.pushKey(IUWP_KEY_TEXT, u"x\xd800") && !q.pushKey(IUWP_KEY_TEXT, u"\xdc00"));
    CHECK(q.pushKey(IUWP_KEY_TEXT, u"\U0001f642" + block));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, prefix));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"\U0001f642" + block.substr(2)));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"bb") && !q.pollInput());

    // A failed multi-event insert cannot write a partial prefix or steal UP.
    CHECK(q.push(IUWP_POINTER_DOWN, 8, *origin));
    CHECK(q.pushKey(IUWP_KEY_TEXT, u"1"));
    CHECK(!q.pushKey(IUWP_KEY_TEXT, std::u16string(limit * taps * 2, u'z')));
    for (unsigned i = 0; i < taps * 2 - 3; ++i) CHECK(q.pushKey(IUWP_KEY_TEXT, block));
    CHECK(q.pushKey(IUWP_KEY_TEXT, prefix));
    CHECK(!q.pushKey(IUWP_KEY_DELETE) && !q.pushKey(IUWP_KEY_TEXT, u"z"));
    CHECK(q.push(IUWP_POINTER_UP, 8, *point));
    CHECK(!q.pushKey(IUWP_KEY_RETURN));
    down = q.poll();
    CHECK(down && down->phase == IUWP_POINTER_DOWN);
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"1" + block.substr(1)));
    // Legacy polling discards keyboard events and still delivers the release.
    up = q.poll();
    CHECK(up && up->phase == IUWP_POINTER_UP && up->id == 8);
    CHECK(!q.pollInput() && !q.contact());
    CHECK(q.pushKey(IUWP_KEY_ESCAPE) && q.pushKey(IUWP_KEY_TEXT, u"x"));
    CHECK(matches(q.pollInput(), IUWP_KEY_ESCAPE));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"x"));
    CHECK(q.pushKey(IUWP_KEY_DELETE) && !q.poll() && !q.pollInput());
    return 0;
}

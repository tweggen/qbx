// tw/mix module test: twCompColumn::xfadeSpanOf (QBX-196) against what the
// column RENDERS.
//
// The query exists so a painter can draw a comp boundary's crossfade as the
// span the audio applies there, and its whole value is that it is the SAME
// computation as the render's. So every case below asks it, and then MEASURES
// the crossfade in a frozen page and requires the two to agree, frame for
// frame -- and both to agree with a number derived by hand from the rule, so a
// change to the shared body cannot pass by moving both sides together.
//
// The cases are chosen where the clamps BITE (plan 53 §4.1 / proposal 43 N3),
// because that is where a second interpretation would disagree with the sound:
//   - a declared xfade, unclamped;
//   - no declared xfade, with a project auto-fade (the case a painter reading
//     twCompSegment::xfade gets wrong on every new project);
//   - a declared xfade longer than the gap to the NEXT boundary;
//   - the OUTGOING take's extent ending just past the boundary;
//   - the INCOMING take's extent starting AT the boundary, which clamps the
//     fade to nothing and leaves a hard cut;
//   - a first segment that starts after 0: a real join, never faded.
#include "tw/mix/twcompcolumn.h"
#include "tw/graph/twcomponent.h"
#include "tw/graph/tw303aenv.h"
#include "tw/pages/tw_output_page.h"

#include <cstdio>
#include <memory>
#include <vector>

static int failures = 0;
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (cond) { printf("ok   %s\n", msg); }                             \
        else      { printf("FAIL %s\n", msg); ++failures; }                 \
    } while (0)

// A take that plays one constant, so the crossfade is legible in the output:
// outside a fade a frame is EXACTLY one take's value, inside one it is a blend
// that equals neither (equal-power weights in (0, 1) and values of opposite
// sign), and silence (0) is distinguishable from both.
class ConstComponent : public twComponent {
public:
    ConstComponent(tw303aEnvironment &e, float v) : twComponent(e), v_(v) {}
    bool isSeekable() const override { return true; }
    int seekTo(offset_t) override { return 0; }
    void reset() override {}
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        for (length_t i = 0; i < n; ++i) out[i] = v_;
        return n;
    }
    void createOutputLatches() override {}
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "const"; }
private:
    float v_;
};

static const float A = 1.0f;     // take 0
static const float B = -1.0f;    // take 1

struct Fixture {
    std::vector<twCompSegment>            segs;
    int                                   active = 0;
    int64_t                               autoXfade = 0;
    std::vector<twCompColumn::TakeExtent> ext{ {0, -1}, {0, -1} };
};

// What the column RENDERS at the boundary a fixture's segment `seg` starts,
// read back out of a frozen page: the frame before the first one that is not
// the outgoing value starts the fade (its weight is exactly 0 there), and the
// first frame that is the incoming value ends it. A boundary where the first
// change IS the incoming value is a hard cut.
static twCompColumn::XfadeSpan measured(const std::vector<float> &out,
                                        offset_t from, float vOut, float vIn)
{
    twCompColumn::XfadeSpan s;
    offset_t f = from;
    while (f < (offset_t)out.size() && out[(size_t)f] == vOut) ++f;
    if (f >= (offset_t)out.size()) { s.start = -1; return s; }
    if (out[(size_t)f] == vIn) { s.start = f; s.len = 0; return s; }
    s.start = f - 1;
    while (f < (offset_t)out.size() && out[(size_t)f] != vIn) ++f;
    s.len = (int64_t)(f - s.start);
    return s;
}

static std::vector<float> render(tw303aEnvironment &env, const Fixture &fx)
{
    auto t0 = std::make_shared<ConstComponent>(env, A);
    auto t1 = std::make_shared<ConstComponent>(env, B);
    t0->init();
    t1->init();
    auto col = std::make_shared<twCompColumn>(env, 1);
    col->init();
    std::vector<twCompColumn::ResolveFn> fns;
    fns.push_back([t0](offset_t p) { return twResolvedClip{ t0, p }; });
    fns.push_back([t1](offset_t p) { return twResolvedClip{ t1, p }; });
    col->setTakes(std::move(fns));
    for (int i = 0; i < (int)fx.ext.size(); ++i)
        col->setInputExtent(i, fx.ext[(size_t)i].start, fx.ext[(size_t)i].len);
    col->setAutoXfade(fx.autoXfade);
    col->setCompMap(twCompMap(fx.segs).normalized(), fx.active);
    auto page = col->freezePage(0, nullptr, 0, 0, env.getSRate(), nullptr);
    std::vector<float> out;
    if (!page) return out;
    const sample_t *s = page->channelPtr(0);
    out.assign(s, s + page->validFrames);
    return out;
}

static twCompColumn::XfadeSpan query(const Fixture &fx, size_t segIndex)
{
    const twCompMap map = twCompMap(fx.segs).normalized();
    return twCompColumn::xfadeSpanOf(
        map, fx.active, (int)fx.ext.size(), fx.autoXfade, segIndex,
        [&fx](int t) { return fx.ext[(size_t)t]; });
}

// The query, the render and the hand-derived number must all agree.
static void agree(tw303aEnvironment &env, const char *name, const Fixture &fx,
                  size_t segIndex, offset_t scanFrom, float vOut, float vIn,
                  offset_t wantStart, int64_t wantLen)
{
    const twCompColumn::XfadeSpan q = query(fx, segIndex);
    const std::vector<float> out = render(env, fx);
    const twCompColumn::XfadeSpan m = measured(out, scanFrom, vOut, vIn);
    printf("     %s: query [%lld,+%lld) render [%lld,+%lld) want [%lld,+%lld)\n",
           name, (long long)q.start, (long long)q.len, (long long)m.start,
           (long long)m.len, (long long)wantStart, (long long)wantLen);
    char msg[256];
    snprintf(msg, sizeof msg, "%s: the query is the fade the render applies", name);
    CHECK(q.start == m.start && q.len == m.len, msg);
    snprintf(msg, sizeof msg, "%s: ...and it is the rule's own number", name);
    CHECK(q.start == wantStart && q.len == wantLen, msg);
}

int main()
{
    tw303aEnvironment env;

    {   // A declared crossfade, nothing clamps it.
        Fixture fx;
        fx.segs = { {0, 0, 0}, {10000, 1, 400} };
        agree(env, "declared, unclamped", fx, 1, 0, A, B, 9800, 400);
    }
    {   // NO declared crossfade: the 3 ms auto-fade at 48 kHz stands in.
        Fixture fx;
        fx.segs = { {0, 0, 0}, {10000, 1, 0} };
        fx.autoXfade = 144;
        agree(env, "auto-fade, no xfade declared", fx, 1, 0, A, B, 9928, 144);
        // ...and with no auto-fade either it is a hard cut.
        fx.autoXfade = 0;
        agree(env, "no xfade, no auto-fade", fx, 1, 0, A, B, 10000, 0);
    }
    {   // Declared 2000 but the next boundary is 600 away: clamped to 600.
        Fixture fx;
        fx.segs = { {0, 0, 0}, {10000, 1, 2000}, {10600, 0, 0} };
        agree(env, "neighbour clamp", fx, 1, 0, A, B, 9700, 600);
    }
    {   // The OUTGOING take's material ends 100 frames past the boundary:
        // clamped to twice that.
        Fixture fx;
        fx.segs = { {0, 0, 0}, {10000, 1, 400} };
        fx.ext[0] = { 0, 10100 };
        agree(env, "outgoing extent clamp", fx, 1, 0, A, B, 9900, 200);
    }
    {   // The INCOMING take's material starts AT the boundary: nothing to fade
        // across, so a hard cut -- and an auto-fade there vanishes too.
        Fixture fx;
        fx.segs = { {0, 0, 0}, {10000, 1, 400} };
        fx.ext[1] = { 10000, 20000 };
        fx.autoXfade = 144;
        agree(env, "incoming extent starts at the boundary", fx, 1, 0, A, B,
              10000, 0);
    }
    {   // A FIRST segment after 0 is a real join (active take -> segment 0's)
        // that the render never fades, auto-fade or not.
        Fixture fx;
        fx.segs = { {5000, 1, 0} };
        fx.autoXfade = 144;
        agree(env, "first segment, never faded", fx, 0, 0, A, B, 5000, 0);
    }

    printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures,
           failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}

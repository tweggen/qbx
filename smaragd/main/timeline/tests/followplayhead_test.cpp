// Gate for QBX-237 (and QBX-142's catch-up): follow-the-playhead's ONE decision, sfollow::decide
// (app/timeline/sfollowplayhead.h). The view (SMVActualView::followLocator)
// only gathers the State and applies the answer; the .qxa
// follow_playhead_conditions drives that wiring through the real view.
//
// THE SHAPE OF EVERY SECTION: start from a state in which EVERY condition
// allows a scroll and the playhead is far outside the view (so the answer is
// "page"), then flip exactly ONE input. A section can therefore fail only
// for the condition it names -- the rule is a chain of early-outs, and a
// state that two conditions refuse at once would pass with either deleted.

#include "app/timeline/sfollowplayhead.h"

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void check( bool ok, const std::string &what )
{
    std::printf( "%s %s\n", ok ? "ok  " : "FAIL", what.c_str() );
    if( !ok ) ++g_failures;
}

constexpr long long SPAN = 100000;   // frames from the left edge to the right
constexpr long long LEFT = 200000;

// Every condition allows; the playhead is a whole span past the right edge.
sfollow::State allowing()
{
    sfollow::State s;
    s.enabled = true;
    s.sounding = true;
    s.advancing = true;
    s.interacting = false;
    s.holdArmed = false;
    s.msSinceManualScroll = 0;
    s.leftOffset = LEFT;
    s.visibleSpan = SPAN;
    s.playhead = LEFT + 2 * SPAN;
    return s;
}

const long long PAGED_TO = LEFT + 2 * SPAN - SPAN / 10;   // LEAD_IN of the span

std::string why( const sfollow::Decision &d ) { return sfollow::whyName( d.why ); }

}  // namespace

// This test's main(): run as `smaragd --unit-test followplayhead_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_followplayhead_test( int /*argc*/, char ** /*argv*/ )
{
    // --- the control: everything allows, so it pages ------------------------
    {
        const auto d = sfollow::decide( allowing() );
        check( d.scroll && d.newLeft == PAGED_TO && d.why == sfollow::Why::PagedIntoView,
               "control: off-screen playhead, every condition allowing -> pages to "
               "playhead - span/10 (got " + why( d ) + ", newLeft "
               + std::to_string( d.newLeft ) + ")" );
    }

    // --- condition 1: the option ---------------------------------------------
    {
        auto s = allowing(); s.enabled = false;
        const auto d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Off,
               "off: SOpt::FollowPlayhead unchecked never scrolls (got " + why( d ) + ")" );
    }

    // --- condition 2: the root is not being heard -----------------------------
    {
        auto s = allowing(); s.sounding = false;
        const auto d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Resting,
               "resting: a resting cursor is not chased (got " + why( d ) + ")" );
    }

    // --- condition 3: a gesture is under way ----------------------------------
    {
        auto s = allowing(); s.interacting = true;
        const auto d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Interacting,
               "interacting: no scroll while a drag / range drag / drop is under way (got "
               + why( d ) + ")" );
    }

    // --- condition 4: the hold after a manual scroll --------------------------
    {
        auto s = allowing(); s.holdArmed = true; s.msSinceManualScroll = 0;
        auto d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Held && !d.holdExpired,
               "held: just after a manual scroll, no scroll (got " + why( d ) + ")" );

        s.msSinceManualScroll = sfollow::HOLD_MS - 1;
        d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Held && !d.holdExpired,
               "held: 1 ms before the hold ends, still no scroll (got " + why( d ) + ")" );

        s.msSinceManualScroll = sfollow::HOLD_MS;
        d = sfollow::decide( s );
        check( d.scroll && d.newLeft == PAGED_TO && d.holdExpired,
               "held: AT the hold's end it pages and reports the hold expired (got "
               + why( d ) + ")" );
    }
    check( sfollow::HOLD_MS == 5000, "the hold is 5 s (AC-g1, timeline CONTRACT inv. 26)" );

    // An expired hold is reported even when something else refuses, so the
    // view clears its flag and the hold cannot outlive a gesture for ever.
    {
        auto s = allowing(); s.interacting = true;
        s.holdArmed = true; s.msSinceManualScroll = sfollow::HOLD_MS + 1;
        const auto d = sfollow::decide( s );
        check( !d.scroll && d.holdExpired,
               "an expired hold is reported while a gesture still refuses" );
    }

    // --- where it pages: inside the view, the forward edge, either side ------
    {
        auto s = allowing(); s.playhead = LEFT + SPAN / 2;
        auto d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Visible,
               "visible mid-span: stays (got " + why( d ) + ")" );

        s.playhead = LEFT + ( SPAN * 79 ) / 100;
        d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Visible,
               "79 % across: stays (got " + why( d ) + ")" );

        s.playhead = LEFT + ( SPAN * 80 ) / 100;
        d = sfollow::decide( s );
        check( d.scroll && d.why == sfollow::Why::PagedForward
                   && d.newLeft == s.playhead - SPAN / 10,
               "80 % across while advancing: pages forward (got " + why( d ) + ")" );

        s.advancing = false;
        d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Visible,
               "80 % across NOT advancing: stays, the edge is a forward trigger (got "
               + why( d ) + ")" );

        s = allowing(); s.playhead = LEFT + SPAN;   // exactly the exclusive right edge
        d = sfollow::decide( s );
        check( d.scroll && d.why == sfollow::Why::PagedIntoView,
               "at the right edge (exclusive): outside, pages into view (got " + why( d ) + ")" );

        s = allowing(); s.playhead = LEFT - 1;       // just LEFT of the view
        d = sfollow::decide( s );
        check( d.scroll && d.why == sfollow::Why::PagedIntoView
                   && d.newLeft == LEFT - 1 - SPAN / 10,
               "left of the view while advancing: pages back to it (got " + why( d ) + ")" );

        s.advancing = false;                          // a loop wrap
        d = sfollow::decide( s );
        check( d.scroll && d.why == sfollow::Why::PagedIntoView,
               "left of the view on a backward jump (loop wrap): pages to it (got "
               + why( d ) + ")" );

        s = allowing(); s.leftOffset = 500000; s.playhead = 3000;
        d = sfollow::decide( s );
        check( d.scroll && d.newLeft == 0,
               "a target before the timeline's start clamps to 0" );

        s = allowing(); s.leftOffset = 0; s.playhead = SPAN / 20;   // left-clamped and in view
        d = sfollow::decide( s );
        check( !d.scroll, "in view at the timeline's start: stays" );

        s = allowing(); s.visibleSpan = 0;
        d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::NoSpan,
               "an unsized view (span 0) never scrolls (got " + why( d ) + ")" );
    }


    // --- QBX-142: what a gesture defers, and the catch-up on release ---------
    // decide() still says whether the flip it refused WOULD have happened, and
    // catchUp() flips once only for a cursor that has LEFT the span.
    {
        auto s = allowing(); s.interacting = true;            // off screen
        auto d = sfollow::decide( s );
        check( !d.scroll && d.why == sfollow::Why::Interacting && d.deferred,
               "a gesture held back a flip: deferred (got " + why( d ) + ")" );

        s.playhead = LEFT + ( SPAN * 80 ) / 100;               // past the edge
        d = sfollow::decide( s );
        check( !d.scroll && d.deferred,
               "a gesture held back a forward page at 80 %: deferred" );

        s.playhead = LEFT + SPAN / 2;                         // nothing owed
        d = sfollow::decide( s );
        check( !d.scroll && !d.deferred,
               "a gesture over a cursor mid-span: nothing deferred" );

        s = allowing(); s.interacting = true; s.enabled = false;
        d = sfollow::decide( s );
        check( !d.scroll && !d.deferred && d.why == sfollow::Why::Off,
               "the option off outranks the gesture: nothing deferred" );

        s = allowing(); s.interacting = true;
        s.holdArmed = true; s.msSinceManualScroll = 0;
        d = sfollow::decide( s );
        check( !d.scroll && !d.deferred,
               "a gesture inside a hold: the hold would refuse too, nothing deferred" );
    }
    {
        // Released with the cursor off screen: ONE flip, by the ordinary rule.
        auto s = allowing(); s.interacting = true;   // the flag is ignored
        auto d = sfollow::catchUp( s );
        check( d.scroll && d.newLeft == PAGED_TO && d.why == sfollow::Why::CaughtUp,
               "catch-up, cursor off screen: flips to playhead - span/10 (got "
               + why( d ) + ")" );

        s = allowing(); s.playhead = LEFT - 1;       // a loop wrap, left of it
        d = sfollow::catchUp( s );
        check( d.scroll && d.why == sfollow::Why::CaughtUp
                   && d.newLeft == LEFT - 1 - SPAN / 10,
               "catch-up, cursor left of the view: flips back to it" );

        // Released with the cursor still in view, even past 80 %: no flip.
        s = allowing(); s.playhead = LEFT + ( SPAN * 90 ) / 100;
        d = sfollow::catchUp( s );
        check( !d.scroll && d.newLeft == LEFT && d.why == sfollow::Why::Visible,
               "catch-up, cursor in view at 90 %: stays (got " + why( d ) + ")" );
        // ...where the ordinary rule WOULD page (the control for the line above).
        d = sfollow::decide( s );
        check( d.scroll && d.why == sfollow::Why::PagedForward,
               "control: the ordinary rule pages that cursor forward" );

        s = allowing(); s.playhead = LEFT + SPAN / 2;
        d = sfollow::catchUp( s );
        check( !d.scroll, "catch-up, cursor mid-span: stays" );

        // The other conditions refuse a catch-up exactly as they refuse a flip.
        s = allowing(); s.enabled = false;
        check( !sfollow::catchUp( s ).scroll, "catch-up with the option off: stays" );
        s = allowing(); s.sounding = false;
        check( !sfollow::catchUp( s ).scroll, "catch-up on a resting root: stays" );
        s = allowing(); s.holdArmed = true; s.msSinceManualScroll = 0;
        check( !sfollow::catchUp( s ).scroll,
               "catch-up inside a hold (a drag past the edge armed one): stays" );
        s = allowing(); s.visibleSpan = 0;
        check( !sfollow::catchUp( s ).scroll, "catch-up on an unsized view: stays" );
    }

    std::printf( "%d failure(s)\n", g_failures );
    return g_failures == 0 ? 0 : 1;
}

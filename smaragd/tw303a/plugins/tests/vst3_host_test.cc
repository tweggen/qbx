// vst3_host_test - the host objects a VST3 plugin talks to, driven directly.
//
// QBX-313: IComponentHandler2::setDirty is how a VST3 plugin says "state you
// save for me changed, and no parameter did" (NassauEQ's analyzer mode). The
// host's handler must OFFER the interface, REPORT setDirty(true) to the editor
// poll, and NOT report one raised from inside a call the host made (setState:
// a plugin answering a project load is not a modification).
//
// There is no headless route to a VST3 editor poll from a real view
// (twtestvst3.cpp's createView returns nullptr), so the qxa cases
// plugin_state_dirty_marks_modified and plugin_state_edit_frozen_pages gate
// the end-to-end path through the CLAP fixtures, and this gates the VST3 half
// up to the format-neutral feedback: the handler, and (QBX-435) the editor's
// poll() that copies setDirty into twEditorFeedback::stateDirty - the field
// SPluginNativeEditor answers by marking the project modified AND re-freezing
// the insert. A twVst3Editor over no view polls exactly as one over a view
// does: poll() reads the handler and nothing else.

#include "twvst3editor.h"
#include "twvst3host.h"

#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <iostream>
#include <thread>

using namespace Steinberg;

namespace {

int g_failures = 0;

bool check( bool cond, const char *what )
{
    std::cout << ( cond ? "  [PASS] " : "  [FAIL] " ) << what << std::endl;
    if( !cond ) ++g_failures;
    return cond;
}

}  // namespace

int main()
{
    std::cout << "=== VST3 host: IComponentHandler2::setDirty (QBX-313) ===" << std::endl;

    audio::twVst3ComponentHandler handler;
    Vst::IComponentHandler *h1 = &handler;

    // 1. Offered: through queryInterface (what EditController::
    // setComponentHandler asks) and through IPlugInterfaceSupport.
    Vst::IComponentHandler2 *h2 = nullptr;
    const tresult qr = h1->queryInterface( Vst::IComponentHandler2::iid, (void **)&h2 );
    if( !check( qr == kResultOk && h2 != nullptr,
                "the handler answers queryInterface(IComponentHandler2)" ) )
        return 1;
    check( (void *)h2 == (void *)static_cast<Vst::IComponentHandler2 *>( &handler ),
           "...with its IComponentHandler2 leg, not the IComponentHandler one" );
    {
        // Back from the second leg to the first: one object.
        Vst::IComponentHandler *back = nullptr;
        check( h2->queryInterface( Vst::IComponentHandler::iid, (void **)&back ) == kResultOk &&
                   back == h1,
               "IComponentHandler2 -> IComponentHandler gives the same handler" );
        if( back ) back->release();
    }
    audio::twVst3PlugInterfaceSupport support;
    check( support.isPlugInterfaceSupported( Vst::IComponentHandler2::iid ) == kResultTrue,
           "IPlugInterfaceSupport lists IComponentHandler2" );

    // 2. Reported, once.
    check( !handler.takeDirtyFlag(), "nothing is reported before any setDirty" );
    check( h2->setDirty( true ) == kResultOk, "setDirty(true) is accepted" );
    check( handler.takeDirtyFlag(), "setDirty(true) is reported" );
    check( !handler.takeDirtyFlag(), "...once: taking it clears it" );
    h2->setDirty( true );
    h2->setDirty( true );
    check( handler.takeDirtyFlag() && !handler.takeDirtyFlag(),
           "two marks between polls are one report" );

    // 3. setDirty(false) is the plugin saying it is clean, which only a save
    // decides: nothing to report.
    h2->setDirty( false );
    check( !handler.takeDirtyFlag(), "setDirty(false) reports nothing" );

    // 4. Inside a call the host made, on that thread: not news.
    {
        audio::twVst3HostCallScope scope( &handler );
        h2->setDirty( true );
    }
    check( !handler.takeDirtyFlag(),
           "setDirty(true) from inside a host-initiated call is not reported" );
    // ...while the same mark from ANOTHER thread during that call still is.
    {
        audio::twVst3HostCallScope scope( &handler );
        std::thread other( [h2] { h2->setDirty( true ); } );
        other.join();
    }
    check( handler.takeDirtyFlag(),
           "setDirty(true) from another thread during a host call is reported" );

    // 5. The rest of IComponentHandler2 answers honestly and changes nothing.
    check( h2->startGroupEdit() == kResultOk && h2->finishGroupEdit() == kResultOk,
           "startGroupEdit / finishGroupEdit are accepted" );
    check( h2->requestOpenEditor( "editor" ) == kNotImplemented,
           "requestOpenEditor says it is not implemented" );
    check( !handler.takeDirtyFlag() && !handler.takeEditFlag(),
           "...and none of them is reported as a change" );

    // 6. THE EDITOR'S POLL carries the mark into the feedback the app acts on
    // (QBX-435: mark the project modified AND re-freeze the insert), and it is
    // the same one field CLAP's guiDrain() fills, so the app has one route.
    {
        audio::twVst3Editor editor( nullptr, &handler, {} );
        check( editor.poll().empty(), "an editor poll with nothing pending reports nothing" );
        h2->setDirty( true );
        const audio::twEditorFeedback fb = editor.poll();
        check( fb.stateDirty, "the editor's poll reports setDirty(true) as stateDirty" );
        check( !fb.restartRequested && fb.edits.empty(),
               "...and as nothing else: no restart, no parameter edit" );
        check( !editor.poll().stateDirty, "...once: the next poll reports nothing" );

        // kParamValuesChanged ALONE is not a state mark (QBX-435, plugins
        // CONTRACT inv. 69) and not a restart; since QBX-450 (inv. 75) it is
        // reported on a field of its own, which the app hands to the slot's
        // debounced state compare - a preset the plugin loaded itself.
        Vst::IComponentHandler *ch = &handler;
        ch->restartComponent( Vst::kParamValuesChanged );
        const audio::twEditorFeedback fv = editor.poll();
        check( !fv.stateDirty && !fv.restartRequested,
               "restartComponent(kParamValuesChanged) alone is neither a state mark "
               "nor a restart" );
        check( fv.paramValuesChanged,
               "...but it IS reported as paramValuesChanged (QBX-450)" );
        check( !editor.poll().paramValuesChanged, "...once: the next poll reports nothing" );

        // Raised from inside a call the host made (its activation, reset,
        // restart or state load) it answers US and must not reach the app: a
        // re-freeze on it would re-provoke the reset (inv. 53's livelock).
        {
            audio::twVst3HostCallScope scope( &handler );
            ch->restartComponent( Vst::kParamValuesChanged );
        }
        check( !editor.poll().paramValuesChanged,
               "kParamValuesChanged from inside a host-initiated call is not reported" );

        // Beside another flag it is still a values report, and the other
        // flag is still a restart.
        ch->restartComponent( Vst::kParamValuesChanged | Vst::kParamTitlesChanged );
        const audio::twEditorFeedback fb2 = editor.poll();
        check( fb2.paramValuesChanged && fb2.restartRequested,
               "kParamValuesChanged | kParamTitlesChanged: a values report AND a restart" );
        check( !fb2.empty(), "a feedback carrying only a values report is not empty" );
    }

    h2->release();

    std::cout << ( g_failures ? "FAILED" : "all passed" ) << std::endl;
    return g_failures == 0 ? 0 : 1;
}

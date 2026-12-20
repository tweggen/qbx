/* twtestclap — an in-repo CLAP plugin used as a BUILD-TIME TEST FIXTURE.
 *
 * proposal 08 M1, extended by proposal 37 P2. Without this, the only way to
 * exercise the real CLAP load path (LoadLibrary/dlopen -> clap_entry -> factory
 * -> activate -> process -> params -> events -> state) is to install a
 * third-party plugin on the machine running the tests, which no CI and no fresh
 * checkout can be asked to do. This module is built as a MODULE library named
 * twtestclap.clap and its absolute path is handed to plugins_test as a compile
 * definition.
 *
 * It is written in C on purpose: a C DLL has no libstdc++/libgcc import, so it
 * loads regardless of where the test binary runs from or what is on PATH.
 *
 * TWENTY entry points:
 *
 *   tw.test.clap.gain         2 in / 2 out effect     (M1)
 *   tw.test.clap.stereoskew   2 in / 2 out effect     (M3)
 *   tw.test.clap.sine         0 in / stereo + aux out INSTRUMENT   (37 P2)
 *   tw.test.clap.arp          note in / note out      (37 P2)
 *   tw.test.clap.gui          gain + a WINDOWLESS clap.gui          (33 M6)
 *   tw.test.clap.restart      gui + request_restart on every reset
 *   tw.test.clap.reopen       gui that answers 0x0 after its first attach (QBX-219)
 *   tw.test.clap.split        stereo in / stereo main + stereo AUX out   (55 M1)
 *   tw.test.clap.monosplit    split with every port MONO                 (55 M2)
 *   tw.test.clap.duck         stereo in + stereo SIDECHAIN in / stereo out (55 M3)
 *   tw.test.clap.splittail    split whose main out is a DECAYING ENVELOPE  (QBX-264)
 *   tw.test.clap.dirty        gui whose show() calls clap_host_state::mark_dirty (QBX-313)
 *   tw.test.clap.sine.midi    the sine with a MIDI-1.0-only note input       (QBX-341)
 *   tw.test.clap.latency      gain + a RUNTIME latency, re-reported on every reset
 *                                                       (proposal 60 M1, QBX-406)
 *   tw.test.clap.monogain     gain with MONO ports: 1 in / 1 out          (QBX-226)
 *   tw.test.clap.widen        gain, 1 in / 2 out: MONO IN, STEREO OUT     (QBX-226)
 *   tw.test.clap.guiproc      gui whose knob asks for a flush only while it is
 *                             NOT processing, as iPlug2 does             (QBX-226)
 *   tw.test.clap.statelevel   gui whose show() changes the SOUND through saved
 *                             state that is NOT a parameter, then calls
 *                             clap_host_state::mark_dirty               (QBX-435)
 *   tw.test.clap.statetoggle  statelevel whose hide() puts Level back to 1 and
 *                             marks again: a change undone        (QBX-435)
 *   tw.test.clap.dirtyloop    dirty that ALSO marks from every params.flush()
 *                             while shown, i.e. on every editor poll, with no
 *                             change at all: the worst marker      (QBX-435)
 *   tw.test.clap.rescanlevel  gui whose show() moves the Gain parameter to 2.5
 *                             INSIDE the plugin and says so only through
 *                             clap_host_params::rescan(VALUES)     (QBX-450)
 *   tw.test.clap.rescanloop   gui that calls rescan(VALUES) from every
 *                             params.flush() while shown, changing nothing:
 *                             the worst rescanner                  (QBX-450)
 *   tw.test.clap.rescanreset  gui that calls rescan(VALUES) from activate(),
 *                             reset() and state load, always - a values
 *                             report ANSWERING the host's own calls (QBX-450)
 *
 * --- tw.test.clap.statelevel (QBX-435) ------------------------------------------
 *
 * A preset chosen in a plugin's own browser, reduced to what a host can see. The
 * gain effect (param 0 "Gain", out = in * gain) with one more multiplier, LEVEL,
 * that is saved with the instance and is NOT a parameter: the host can neither
 * read it nor automate it, and hears that it moved only through
 * clap_host_state::mark_dirty(). show() moves Level from 1 to 2.5 at once - the
 * DSP follows its own GUI, as a real plugin's does - and then marks the state
 * dirty. It turns no knob and asks for no flush, so no parameter edit can stand
 * in for what is measured:
 *
 *   out = in * gain * level          level: 1 (default) -> 2.5 on show()
 *
 * clap.state is 32 bytes for this id, always: Gain, Report, Clip and Level as
 * little-endian doubles. A NEW id, so every other gain-shaped fixture's blob is
 * byte-identical.
 *
 * --- tw.test.clap.rescanlevel / rescanloop / rescanreset (QBX-450) --------------
 *
 * A preset change a plugin reports the OTHER standard ways: not mark_dirty()
 * but clap_host_params::rescan(CLAP_PARAM_RESCAN_VALUES) ("re-read every
 * value"), which is what JUCE-style wrappers send for a program change. All
 * three are the gain effect with the gain blob (no new state layout):
 *
 *   rescanlevel   show(): Gain 1 -> 2.5 set INSIDE the plugin - no out-event,
 *                 no request_flush - then rescan(VALUES). The host can hear
 *                 of it only through the rescan, and getParam() shows it only
 *                 if the host re-read the values.
 *   rescanloop    rescan(VALUES) from every params.flush() while shown, i.e.
 *                 on every editor poll, with nothing changed.
 *   rescanreset   rescan(VALUES) from activate(), reset() and state load,
 *                 unconditionally - iPlug2's latency re-report habit applied
 *                 to values. Each answers a call the HOST made (plugins
 *                 CONTRACT inv. 53's livelock shape); show() changes nothing.
 *
 * --- tw.test.clap.monogain / tw.test.clap.widen (QBX-226) -----------------------
 *
 * The two port layouts an iPlug2 plugin reports when its PLUG_CHANNEL_IO lists
 * a mono configuration FIRST: iPlug2's CLAP audio_ports answers with config 0
 * ("1-1 2-2" -> 1 in / 1 out, nassau-zermatt; "1-2 2-2" -> 1 in / 2 out,
 * nassau-bloom), and a host that never selects another configuration sees only
 * that one. Both are the gain effect (param 0 "Gain", 0..4, default 1, the same
 * state blob). widen's second output is its one input times gain, times 0.5,
 * so the two outputs are told apart by level:
 *
 *   monogain   out[0] = in[0] * gain
 *   widen      out[0] = in[0] * gain,   out[1] = in[0] * gain * 0.5
 *
 * --- tw.test.clap.guiproc (QBX-226) ---------------------------------------------
 *
 * tw.test.clap.gui with iPlug2's habit about request_flush. A knob turned in an
 * iPlug2 editor moves the DSP at once and queues the edit for the host; the
 * plugin calls clap_host_params->request_flush ONLY when it is not between
 * start_processing() and stop_processing() (IPlugCLAP::FlushParamsIfNeeded),
 * because a processing plugin expects process() to come and carry the edit out.
 * show() stands in for the knob: Gain goes to 2.5 internally, the edit is
 * queued, and the flush is requested only when the instance is not processing.
 *
 * --- tw.test.clap.latency (proposal 60 §5, M1) ---------------------------------
 *
 * THE PDC FIXTURE. The gain arithmetic followed by a real delay line of
 * Latency frames, on a stereo main in/out:
 *
 *   id 0  "Gain"     0 .. 4, default 1          y = x * gain
 *   id 1  "Latency"  0 .. 96000, default 1000,  out[t] = y[t - Latency]
 *                    stepped, automatable       (reported through clap.latency)
 *
 * The delay line is a ring of 96001 frames per channel allocated when the
 * instance is created, so a Latency change never allocates: it moves the read
 * position, exactly as a real delay does, and the value applies from its
 * event's frame. reset() clears the ring, so the first Latency frames after a
 * reset are silence. The default is 1000 (the QBX-369 measurement's N), so an
 * instance with no state is latent out of the box and a case that only
 * inserts it caches the right number at prepare.
 *
 * IT RE-REPORTS THE WAY iPlug2 DOES (D7, trap T1). latency.get answers the
 * CURRENT Latency at once, and request_restart() is called UNCONDITIONALLY on
 * every reset() and on every Latency value that reaches it (a parameter event
 * in process() or flush(), or a state load), whether or not the number moved.
 * When the host vends clap.latency, activate() calls its changed(), which is
 * where CLAP allows it. A host that answers every re-report by invalidating
 * pages livelocks on this fixture; that is what it is for.
 *
 * clap.state is 16 bytes: Gain and Latency as little-endian doubles. It is a
 * NEW id, so tw.test.clap.gain's blob and every case that loads it are
 * byte-identical, and tw.test.clap.gain's own TW_TESTCLAP_LATENCY switch
 * (QBX-400, qxa.effect_latency_preroll) is untouched.
 *
 * --- tw.test.clap.duck (proposal 55 §5, M3) ------------------------------------
 *
 * A KEYED HARD GATE, for the sidechain gates. Stereo main in/out plus a stereo
 * SIDECHAIN input (port 1, not main, so the plugin's input bus 1). The key is
 * "on" from the first frame whose absolute key value (on any sidechain channel)
 * exceeds Threshold until TW_DUCK_HOLD (2048) frames after the last such frame;
 * while on, out = in * DuckGain, otherwise out = in:
 *
 *   id 0  "Threshold"  0 .. 1, default 0.01
 *   id 1  "Duck Gain"  0 .. 1, default 0.25 (-12.04 dB)
 *
 * No attack or release curve, so the gain is a closed form: more than Hold
 * frames inside a key region the output is exactly 0.25 x the input, outside
 * one it is exactly the input. With no key (a host that feeds the port the
 * zeroed scratch every unkeyed port gets) it is an identity, byte for byte.
 *
 * --- tw.test.clap.split (proposal 55 §5, M1) -----------------------------------
 *
 * An EFFECT with a second output bus, for the aux-routing gates. Main and aux
 * both carry the input, and the aux is a COPY with no arithmetic at all:
 *
 *   aux[c][i]  = in[c][i]
 *   main[c][i] = in[c][i] * MainLevel      (param id 0, default 1.0)
 *
 * so a return track fed by the aux can be compared BYTE FOR BYTE with a plain
 * track playing the same material, and a case can silence the main path with
 * MainLevel 0 and leave nothing but the aux. The aux port is NOT main, so it
 * is the plugin's bus 1.
 *
 * tw.test.clap.monosplit (proposal 55 M2) is the same plugin with every port
 * MONO: 1 in / 1 main out + 1 aux out. On a stereo track a 1->1 plugin runs
 * DualMono (one instance per channel), which is what the return verbs must
 * REFUSE (55 D9) -- the fixture exists so that refusal has a case.
 *
 * --- tw.test.clap.splittail (QBX-264) -------------------------------------------
 *
 * The split with STATE, for the gate that a change of routed aux outputs resets
 * the plugin. Same ports and parameter as tw.test.clap.split, and the aux is
 * the same plain copy; the MAIN out is a peak envelope with a slow release:
 *
 *   env[c]     = max( |in[c][i] * MainLevel|, env[c] * TW_TAIL_DECAY )
 *   main[c][i] = env[c]
 *
 * TW_TAIL_DECAY is 0.999 per frame, so a loud input leaves a tail that is still
 * 1.7 % of its peak 4096 frames later and only underflows after ~100k frames.
 * reset() zeroes env, so after a reset a SILENT input renders exactly 0.0f, and
 * a tail carried across a reconfiguration is visible as non-zero samples there.
 *
 * --- tw.test.clap.gain -------------------------------------------------------
 *
 *   id 0  "Gain"              0 .. 4, default 1      out = in * gain
 *   id 1  "Report Block Size" 0 .. 1, default 0, stepped
 *                             when >= 0.5, every output sample is set to
 *                             (float)frames_count instead of the gain result.
 *                             That is how the host-side chunking test observes
 *                             the block size the plugin actually saw.
 *   id 2  "Clip Threshold"    0 .. 4, default 0 (off)
 *                             when > 0, the gained sample is HARD CLIPPED to
 *                             +/- threshold. Order-sensitive by construction:
 *                             gain-then-clip and clip-then-gain give different
 *                             audio, which is what proposal 37 P3a's fader-move
 *                             ORDER case discriminates with.
 *
 *   NOTE ON THE ID. The brief for P2 says "param id 1 clipThreshold". Id 1 was
 *   already taken by "Report Block Size" (M1), which the host-chunking gate
 *   reads, so the clipper is id 2. Renumbering the existing one would have moved
 *   a live gate's parameter out from under it for no benefit. Recorded in
 *   plan/STATE.md so P3a's case quotes the right id.
 *
 * Parameter values are applied AT THEIR EVENT TIME, not at the top of the block
 * (proposal 37 AC2): the plugin renders the block in segments split at each
 * parameter event. With no mid-block event that is one segment and exactly the
 * arithmetic M1 had, so the effect goldens do not move.
 *
 * clap.state stores the two M1 parameters as little-endian doubles, and appends
 * the clip threshold ONLY when it is non-zero. That keeps a default instance's
 * blob byte-identical to the M1 one — plugin_slot_roundtrip.qxa asserts the
 * exact base64 of a saved chunk — while still persisting the clipper when a
 * project uses it. The loader accepts either length.
 *
 * Deliberate strictness: if process() is ever handed more frames than the host
 * promised at activate(), the plugin returns CLAP_PROCESS_ERROR instead of
 * overrunning. A host-side chunking regression therefore fails loudly.
 *
 * --- tw.test.clap.stereoskew (M3) --------------------------------------------
 *
 * Same params, same ports, but a DEFAULT behaviour that is deliberately both
 * channel-asymmetric AND cross-channel:
 *
 *   out[0] = in[0] * 0.5 * gain  +  in[1] * 1.0 * gain
 *   out[c] = in[c] * 0.5 * gain                          (c >= 1)
 *
 * Two properties are being bought here, and both matter because a qxa action
 * script cannot set a parameter or restore a state chunk before M5 — only
 * DEFAULT behaviour is reachable from a headless render:
 *
 *  - out[0] depends on in[1]. Feed it two identical mono buses (which is what a
 *    track does) and channel 0 comes out at 1.5x. If input 1 were SILENT — the
 *    pre-M3 bug, where a chain built with nBusses == 1 wired only port 0 — it
 *    would come out at 0.5x, and with no plugin at all at 1.0x. Three bands far
 *    enough apart for an RMS assertion to tell them apart.
 *  - out[1] != out[0], so once the sink really is multi-channel the same
 *    fixture proves the per-bus taps carry distinct audio.
 *
 * --- tw.test.clap.sine (proposal 37 P2, design §5.3) -------------------------
 *
 * The reference INSTRUMENT. Features INSTRUMENT|SYNTHESIZER; 0 audio in; a
 * stereo MAIN out plus a mono AUX out (so the descriptor's nOutBuses / aux
 * discovery has something real to report). One note input port declaring
 * CLAP|MIDI with CLAP preferred, so the host's dialect negotiation is exercised.
 *
 * 16 sine voices, oldest-steals, amp = velocity, NO envelope and instant on/off
 * — which is exactly what makes it gateable: the RMS of a held note is
 * velocity/sqrt(2) * gain in closed form, the fundamental is exactly the key's
 * frequency, and silence before the note-on and after the note-off is EXACT
 * (peak < 1e-6), not "small". A voice's phase starts at 0 on note-on, so two
 * runs of "reset, note-on, render N" are byte-identical (AC5).
 *
 * It pushes CLAP_EVENT_NOTE_END on every note-off, so the host's event-OUT path
 * has a producer that is not the arpeggiator.
 *
 * PARAM ID 3, "Stereo Skew" (stepped, default 0 = OFF, added 2026-08-17 for the
 * proposal 37 stereo gates). Off, every main channel carries the same sample -
 * which is what every assertion written before this date measured, and is why
 * the default may never move. On, channels 1.. of the MAIN out are at HALF
 * amplitude, so the rendered file's channel relation is a closed form:
 *
 *     rms(ch0) = velocity/sqrt(2) * gain      rms(ch1) = rms(ch0) / 2
 *
 * An instrument whose outputs are identical cannot distinguish a wide sink from
 * one that duplicates channel 0, which is exactly what qxa.instrument_stereo_
 * render needs to tell apart; the aux out is untouched (still main * 0.5).
 *
 * CLAP_PROCESS_ERROR on an over-size block (as the gain fixture) and on a
 * WILDCARD note-on (key < 0): a host that forwards a wildcard to an instrument
 * has lost the note's identity, and failing loudly beats playing a wrong note.
 *
 * --- tw.test.clap.arp (proposal 37 P2, AC4) ----------------------------------
 *
 * A note-in / note-out plugin with NO audio ports. It holds the keys that are
 * down and emits a NoteOn on a fixed 4096-frame grid with a NoteOff 2048 frames
 * later, through out_events->try_push — the host's twEventOut plumbing under a
 * producer whose output count has a closed form:
 *
 *     notes-on over N frames from a key held at frame 0 = ceil(N / 4096)
 *     each is paired with exactly one note-off (2048 < 4096, so no overlap)
 *
 * The grid counts from reset(), in ABSOLUTE frames, so it is independent of how
 * the host chunks the block.
 */

#include <clap/clap.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* M_PI is not in ISO C and MinGW hides it under _USE_MATH_DEFINES; spelling it
 * out keeps the fixture free of feature-test macros. */
#define TW_PI 3.14159265358979323846

#define TW_TESTCLAP_ID      "tw.test.clap.gain"
#define TW_TESTCLAP_SKEW_ID "tw.test.clap.stereoskew"
#define TW_TESTCLAP_SINE_ID "tw.test.clap.sine"
#define TW_TESTCLAP_SINE_MIDI_ID "tw.test.clap.sine.midi"
#define TW_TESTCLAP_ARP_ID  "tw.test.clap.arp"
#define TW_TESTCLAP_GUI_ID  "tw.test.clap.gui"
#define TW_TESTCLAP_RESTART_ID "tw.test.clap.restart"
#define TW_TESTCLAP_REOPEN_ID  "tw.test.clap.reopen"
#define TW_TESTCLAP_DIRTY_ID   "tw.test.clap.dirty"
#define TW_TESTCLAP_SPLIT_ID   "tw.test.clap.split"
#define TW_TESTCLAP_MONOSPLIT_ID "tw.test.clap.monosplit"
#define TW_TESTCLAP_DUCK_ID    "tw.test.clap.duck"
#define TW_TESTCLAP_SPLITTAIL_ID "tw.test.clap.splittail"
#define TW_TESTCLAP_LATENCY_ID "tw.test.clap.latency"
#define TW_TESTCLAP_MONOGAIN_ID "tw.test.clap.monogain"
#define TW_TESTCLAP_WIDEN_ID   "tw.test.clap.widen"
#define TW_TESTCLAP_GUIPROC_ID "tw.test.clap.guiproc"
#define TW_TESTCLAP_STATELEVEL_ID "tw.test.clap.statelevel"
#define TW_TESTCLAP_STATETOGGLE_ID "tw.test.clap.statetoggle"
#define TW_TESTCLAP_DIRTYLOOP_ID  "tw.test.clap.dirtyloop"
#define TW_TESTCLAP_RESCANLEVEL_ID "tw.test.clap.rescanlevel"
#define TW_TESTCLAP_RESCANLOOP_ID  "tw.test.clap.rescanloop"
#define TW_TESTCLAP_RESCANRESET_ID "tw.test.clap.rescanreset"

/* Which behaviour this instance has. tw.test.clap.gui and
 * tw.test.clap.restart share GAIN's, and are told apart by hasGui /
 * restartsOnReset rather than by a kind of their own. */
enum tw_kind { TW_KIND_GAIN = 0, TW_KIND_SKEW = 1, TW_KIND_SINE = 2, TW_KIND_ARP = 3,
               TW_KIND_SPLIT = 4, TW_KIND_DUCK = 5, TW_KIND_LATENCY = 6 };

/* tw.test.clap.latency: the Latency range, its default, and the ring that
 * holds it (one frame more than the maximum, so a read at w - Latency never
 * meets the write at w). */
#define TW_LAT_MAX     96000u
#define TW_LAT_DEFAULT 1000u
#define TW_LAT_RING    ( TW_LAT_MAX + 1u )

/* tw.test.clap.duck: frames the key stays on after its last hit. */
#define TW_DUCK_HOLD 2048u

/* tw.test.clap.splittail: the main envelope's release per frame. */
#define TW_TAIL_DECAY 0.999f

#define TW_SINE_VOICES 16
#define TW_ARP_GRID    4096u
#define TW_ARP_GATE    2048u

static const char *const s_features[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
                                          CLAP_PLUGIN_FEATURE_UTILITY,
                                          CLAP_PLUGIN_FEATURE_STEREO,
                                          NULL };

static const char *const s_features_inst[] = { CLAP_PLUGIN_FEATURE_INSTRUMENT,
                                               CLAP_PLUGIN_FEATURE_SYNTHESIZER,
                                               CLAP_PLUGIN_FEATURE_STEREO,
                                               NULL };

static const char *const s_features_note[] = { CLAP_PLUGIN_FEATURE_NOTE_EFFECT,
                                               NULL };

static const clap_plugin_descriptor_t s_desc_skew = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_SKEW_ID,
   .name         = "Smaragd Test Stereo Skew",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: gain with every channel above the first at -6 dB",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_ID,
   .name         = "Smaragd Test Gain",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: stereo gain with a block-size reporter and a clipper",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_latency = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_LATENCY_ID,
   .name         = "Smaragd Test Latency",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: gain plus a delay line of a runtime Latency, re-reported on every reset",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_split = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_SPLIT_ID,
   .name         = "Smaragd Test Split",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: stereo main out at MainLevel plus a stereo aux COPY of the input",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_monosplit = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_MONOSPLIT_ID,
   .name         = "Smaragd Test Mono Split",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: the split with every port mono (a DualMono slot on a stereo track)",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_splittail = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_SPLITTAIL_ID,
   .name         = "Smaragd Test Split Tail",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: the split whose main out is a decaying envelope (state that reset() clears)",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_duck = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_DUCK_ID,
   .name         = "Smaragd Test Duck",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: a keyed hard gate, stereo main in/out plus a stereo sidechain in",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_sine = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_SINE_ID,
   .name         = "Smaragd Test Sine",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: 16-voice envelope-less sine instrument",
   .features     = s_features_inst,
};

/* tw.test.clap.sine.midi (QBX-341) - tw.test.clap.sine whose note input
 * offers ONLY CLAP_NOTE_DIALECT_MIDI, so the host's negotiation has one answer
 * and every note reaches the fixture as a raw MIDI 1.0 CLAP_EVENT_MIDI. That
 * is the only way a gate can reach twClapPlugin's MIDI-dialect writer: the
 * plain sine prefers CLAP and gets it.
 *
 * It decodes the bytes the way a MIDI 1.0 synth does: 0x9n k v with v > 0 is
 * a note-on at velocity v/127, and 0x9n k 0 - like 0x8n - is a NOTE-OFF. So a
 * host that writes a note-on at velocity 0 is heard as silence, which is the
 * defect the gate exists to catch. Voices, amplitude and phase are the sine's
 * own: rms of a held note = (v/127)/sqrt(2) * gain. */
static const clap_plugin_descriptor_t s_desc_sine_midi = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_SINE_MIDI_ID,
   .name         = "Smaragd Test Sine (MIDI)",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: the sine instrument, MIDI 1.0 note dialect only",
   .features     = s_features_inst,
};

/* tw.test.clap.gui (proposal 33 M6) - the gain fixture with a clap.gui
 * extension bolted on. It is a SEPARATE ENTRY POINT rather than a flag on
 * tw.test.clap.gain precisely because supportsNativeEditor() is observable:
 * giving gain a GUI would flip qxa.plugin_ui_strip_and_editor's fallback
 * assertion from "generic" to "native" and make a headless run try to open a
 * window.
 *
 * IT CREATES NO WINDOW. create() allocates nothing and set_parent() accepts
 * any handle, which is what lets the whole parameter path be gated with no
 * window system at all - the substance of M6 is where a GUI edit GOES, not
 * where it is drawn. Two triggers stand in for a user turning a knob:
 *
 *   show()          -> queues Begin/2.5/End on param 0 and asks the host to
 *                      flush. This is the route a real plugin uses while
 *                      nothing is rendering, and the one that does not work
 *                      unless the host services request_flush.
 *   set_size(w,h)   -> queues Begin/0.75/End on param 0 WITHOUT asking for a
 *                      flush. It used to come out only through process();
 *                      since QBX-226 the editor poll flushes a processing
 *                      instance unasked (plugins CONTRACT inv. 70), so a
 *                      poll carries it out too.
 *
 * show() also calls host_gui->request_resize(300, 200), so the resize half of
 * twEditorFeedback has a closed form too.
 */
static const clap_plugin_descriptor_t s_desc_gui = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_GUI_ID,
   .name         = "Smaragd Test GUI",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: gain with a windowless clap.gui extension",
   .features     = s_features,
};

/* tw.test.clap.restart - the GUI fixture that asks the host to restart it from
 * activate() and reset(), UNCONDITIONALLY, whether or not anything about it
 * changed.
 *
 * THIS IS NOT A CONTRIVED PLUGIN. It is what iPlug2 does, and by extension what
 * every plugin built on it does: IPlugCLAP::SetLatency() calls
 * clap_host::request_restart() every time it is called, and OnReset() -- which
 * runs from clap_plugin::activate() and clap_plugin::reset() -- reports the
 * latency and then re-pushes every parameter, at least one of which reports it
 * again. The VST3 twin is IPlugVST3::SetLatency() ->
 * IComponentHandler::restartComponent(kLatencyChanged). Neither compares the
 * new number with the old one.
 *
 * What that costs a host is a LIVELOCK, and this fixture is here to hold the
 * door shut on it. twPluginSlotProcessor resets an instance whenever a page
 * arrives out of order; if the host answers the resulting restart by
 * invalidating the render path, the pages are re-frozen out of order, the
 * instance is reset again, and the readahead can never reach the buffer
 * playback waits for. Measured on a real project before the fix: the transport
 * printed "Waiting for readahead to build buffer..." forever.
 *
 * It carries the gui extension because the restart is only DRAINED while a
 * native editor is open (twVst3Editor::poll / twClapPlugin::poll), which is
 * also why the bug needed the plugin's window to be open to appear at all. It
 * deliberately does NOT queue tw.test.clap.gui's knob edit on show(): a
 * parameter edit invalidates the render path in its own right, and this fixture
 * has to leave exactly one thing to measure.
 *
 * The restart is requested SYNCHRONOUSLY from reset(), i.e. on whichever thread
 * the host resets from. That is legal (request_restart is [thread-safe]) and it
 * is the harder case for a host: iPlug2 defers its own to the main thread, so a
 * host that recognised "a restart raised inside a call I just made" by thread
 * would still be caught out by the real thing. */
static const clap_plugin_descriptor_t s_desc_restart = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_RESTART_ID,
   .name         = "Smaragd Test Restart",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that requests a restart on every reset",
   .features     = s_features,
};

/* tw.test.clap.reopen (QBX-219) - the GUI fixture that, like every iPlug2
 * plugin measured on the dev box (NassauAnalogue and NassauEQ, CLAP and VST3
 * alike), answers get_size() with 944x714-style truth on the FIRST attach of an
 * instance and with 0x0 on every attach after it, from set_parent() on. The
 * host used to believe the 0x0 and show the reopened window with no area at
 * all: "close a plugin window and it never opens again".
 *
 * It is also NOT RESIZABLE (can_resize false), as those editors are, because
 * that is the path whose restored position used to drift. Its show() turns no
 * knob, for the same reason tw.test.clap.restart's does not: the case built on
 * it measures windows, and a parameter edit would be a second thing in it. */
static const clap_plugin_descriptor_t s_desc_reopen = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_REOPEN_ID,
   .name         = "Smaragd Test Reopen",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that reports 0x0 after its first attach",
   .features     = s_features,
};

/* tw.test.clap.dirty (QBX-313) - the GUI fixture that, when its window is
 * shown, changes state the host saves and that is NOT a parameter, and says so
 * the standard CLAP way: clap_host_state::mark_dirty(). That is NassauEQ's
 * analyzer strip reduced to what a host can observe - a click that sets the
 * analyzer mode moves no parameter, so the host hears of it only through this
 * call. show() turns no knob, for the same reason tw.test.clap.restart's does
 * not: a parameter edit would make the project modified on its own, and the
 * case built on this fixture has to leave exactly one thing to measure. */
static const clap_plugin_descriptor_t s_desc_dirty = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_DIRTY_ID,
   .name         = "Smaragd Test Dirty",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that marks its state dirty when shown",
   .features     = s_features,
};

/* QBX-226: see the header. */
static const clap_plugin_descriptor_t s_desc_monogain = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_MONOGAIN_ID,
   .name         = "Smaragd Test Mono Gain",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: gain with one mono input and one mono output",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_widen = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_WIDEN_ID,
   .name         = "Smaragd Test Widen",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: gain with a mono input and a stereo output (right at -6 dB)",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_guiproc = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_GUIPROC_ID,
   .name         = "Smaragd Test GUI Processing",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that asks for a flush only while not processing",
   .features     = s_features,
};

/* QBX-435: see the header. */
static const clap_plugin_descriptor_t s_desc_statelevel = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_STATELEVEL_ID,
   .name         = "Smaragd Test State Level",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that changes a saved, non-parameter level and marks its state dirty",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_statetoggle = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_STATETOGGLE_ID,
   .name         = "Smaragd Test State Toggle",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: statelevel whose hide() undoes the level and marks again",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_dirtyloop = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_DIRTYLOOP_ID,
   .name         = "Smaragd Test Dirty Loop",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that marks its state dirty on every flush, changing nothing",
   .features     = s_features,
};

/* QBX-450: see the header. */
static const clap_plugin_descriptor_t s_desc_rescanlevel = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_RESCANLEVEL_ID,
   .name         = "Smaragd Test Rescan Level",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that moves Gain internally and reports it only by params rescan(VALUES)",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_rescanloop = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_RESCANLOOP_ID,
   .name         = "Smaragd Test Rescan Loop",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that calls params rescan(VALUES) on every flush, changing nothing",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_rescanreset = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_RESCANRESET_ID,
   .name         = "Smaragd Test Rescan Reset",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: windowless GUI that calls params rescan(VALUES) from activate, reset and state load",
   .features     = s_features,
};

static const clap_plugin_descriptor_t s_desc_arp = {
   .clap_version = CLAP_VERSION_INIT,
   .id           = TW_TESTCLAP_ARP_ID,
   .name         = "Smaragd Test Arp",
   .vendor       = "Smaragd",
   .url          = "https://github.com/tweggen/qbx",
   .manual_url   = "",
   .support_url  = "",
   .version      = "1.0.0",
   .description  = "Test fixture: note in / note out on a fixed frame grid",
   .features     = s_features_note,
};

typedef struct {
   int      active;    /* 1 while sounding */
   int      key;
   int32_t  noteId;
   int16_t  channel;
   int16_t  port;
   double   velocity;
   double   phase;     /* 0 .. 1 */
   double   phaseInc;
   uint64_t age;       /* for oldest-steals */
} tw_voice_t;

typedef struct {
   clap_plugin_t      base;
   const clap_host_t *host;

   int      kind;
   double   gain;
   double   report;
   double   clip;      /* 0 = off; > 0 = hard clip at +/- clip AFTER the gain */
   double   skew;      /* SINE only: 0 = off; >= 0.5 = right channels at 0.5x */
   uint32_t maxFrames;
   double   sampleRate;
   int      active;

   /* sine */
   tw_voice_t voices[TW_SINE_VOICES];
   uint64_t   voiceAge;

   /* arp */
   int      heldKeys[TW_SINE_VOICES];
   int16_t  heldChans[TW_SINE_VOICES];
   int      nHeld;
   uint64_t arpFrame;      /* absolute frames since reset */
   int      arpOffPending; /* 1 when an off is scheduled */
   uint64_t arpOffAt;      /* absolute frame of the pending off */
   int      arpOffKey;
   int16_t  arpOffChan;
   int32_t  arpOffId;
   int32_t  arpNextId;

   /* tw.test.clap.monosplit: every SPLIT port is mono (proposal 55 M2);
    * tw.test.clap.monogain: the gain's ports are mono (QBX-226) */
   int      monoPorts;
   /* tw.test.clap.widen (QBX-226): mono input, stereo output */
   int      widenPorts;
   /* tw.test.clap.guiproc (QBX-226): request_flush only while not processing */
   int      flushOnlyIdle;
   /* between start_processing() and stop_processing() */
   int      processing;

   /* tw.test.clap.sine.midi (QBX-341): the note input speaks MIDI 1.0 only */
   int      midiDialect;

   /* tw.test.clap.splittail (QBX-264): the main out is env[], see the header */
   int      tailMain;
   float    tailEnv[2];

   /* tw.test.clap.duck (proposal 55 M3) */
   double   duckThreshold;
   double   duckGain;
   uint32_t duckSince;   /* frames since the last key hit; > HOLD = off */

   /* gui (proposal 33 M6) */
   int      hasGui;
   /* tw.test.clap.restart: ask the host to restart us from activate() and
    * reset(), whether or not anything changed. See the descriptor. */
   int      restartsOnReset;
   /* tw.test.clap.reopen: get_size() answers 0x0 once set_parent() has been
    * called more than once on this instance. See the descriptor. */
   int      zeroOnReattach;
   /* tw.test.clap.dirty: show() calls clap_host_state::mark_dirty(). See the
    * descriptor. */
   int      marksDirtyOnShow;
   /* tw.test.clap.statelevel (QBX-435): a saved output level that is NOT a
    * parameter; show() moves it to 2.5 and calls mark_dirty(). See the
    * header. 1.0 for every other id, which leaves their output untouched. */
   int      stateLevelOnShow;
   /* tw.test.clap.dirtyloop: ALSO mark the state dirty from every
    * params.flush() while the GUI is shown - the worst plugin there could be,
    * one that marks on every editor poll and changes nothing (QBX-435). */
   int      marksDirtyEveryFlush;
   /* tw.test.clap.statetoggle: hide() puts Level back to 1 and marks again,
    * so a window of marks ends where it began (QBX-435). */
   int      revertsOnHide;
   /* QBX-450: see the header. rescanLevelOnShow: show() moves Gain to 2.5
    * internally and calls rescan(VALUES). rescanEveryFlush: rescan(VALUES)
    * from every params.flush() while shown. rescanOnHostCall: rescan(VALUES)
    * from activate(), reset() and state load. */
   int      rescanLevelOnShow;
   int      rescanEveryFlush;
   int      rescanOnHostCall;
   double   stateLevel;
   int      guiAttaches;
   int      guiCreated;
   int      guiFloating;
   int      guiShown;
   int      guiParented;
   double   guiScale;
   uint32_t guiW, guiH;
   /* A queued "the user turned a knob" gesture: emitted, in full, by the next
    * flush() or process(). 0 = nothing queued. */
   int      guiPendingEdit;
   double   guiPendingValue;

   /* QBX-369 phase 1, gating QBX-400 (qxa.effect_latency_preroll): when TW_TESTCLAP_LATENCY=N
    * is set in the environment, tw.test.clap.gain REPORTS N frames of latency
    * through clap.latency AND delays its output by exactly N frames (a pure
    * delay line after the gain). Unset or 0: byte-identical to before. */
   uint32_t latency;
   uint32_t latPos;
   float   *latBuf[2];

   /* tw.test.clap.latency (proposal 60 M1): the delay line is a ring of
    * TW_LAT_RING frames, written at ringPos and read Latency frames behind
    * it. `latency` above is the Latency parameter for this kind. */
   float   *ring[2];
   uint32_t ringPos;
} tw_testclap_t;

/* ---------------------------------------------------------------- params */

static uint32_t tc_params_count( const clap_plugin_t *p )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   if( self->kind == TW_KIND_ARP )
      return 0;
   if( self->kind == TW_KIND_SINE )
      return 2;   /* Gain, Stereo Skew */
   if( self->kind == TW_KIND_SPLIT )
      return 1;   /* Main Level */
   if( self->kind == TW_KIND_DUCK )
      return 2;   /* Threshold, Duck Gain */
   if( self->kind == TW_KIND_LATENCY )
      return 2;   /* Gain, Latency */
   return 3;      /* Gain, Report Block Size, Clip Threshold */
}

static bool tc_params_get_info( const clap_plugin_t *p, uint32_t index,
                                clap_param_info_t *info )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   memset( info, 0, sizeof( *info ) );
   if( self->kind == TW_KIND_DUCK ) {
      if( index > 1 )
         return false;
      info->id            = index;
      info->flags         = CLAP_PARAM_IS_AUTOMATABLE;
      info->min_value     = 0.0;
      info->max_value     = 1.0;
      info->default_value = index == 0 ? 0.01 : 0.25;
      strncpy( info->name, index == 0 ? "Threshold" : "Duck Gain", CLAP_NAME_SIZE - 1 );
      return true;
   }
   if( index == 0 ) {
      info->id            = 0;
      info->flags         = CLAP_PARAM_IS_AUTOMATABLE;
      info->min_value     = 0.0;
      info->max_value     = 4.0;
      info->default_value = 1.0;
      strncpy( info->name, self->kind == TW_KIND_SPLIT ? "Main Level" : "Gain",
               CLAP_NAME_SIZE - 1 );
      return true;
   }
   if( self->kind == TW_KIND_SPLIT )
      return false;
   if( self->kind == TW_KIND_LATENCY ) {
      if( index != 1 )
         return false;
      info->id            = 1;
      info->flags         = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_AUTOMATABLE;
      info->min_value     = 0.0;
      info->max_value     = (double)TW_LAT_MAX;
      info->default_value = (double)TW_LAT_DEFAULT;
      strncpy( info->name, "Latency", CLAP_NAME_SIZE - 1 );
      return true;
   }
   if( self->kind == TW_KIND_SINE && index == 1 ) {
      /* STEREO SKEW (proposal 37 stereo gates, 2026-08-17). OFF by default, so
       * every render made before this parameter existed is byte-identical: the
       * two main channels stay the same sample, which is what instrument_sine_
       * render.qxa's channel-0 closed form was written against. Switched ON the
       * right channels drop to HALF amplitude, which is a closed form too
       * (rms ch1 = rms ch0 / 2) and is what makes a channel claim assertable
       * from a FILE at all - an instrument whose two outputs are identical
       * cannot tell a wide sink from a duplicating one. */
      info->id            = 3;
      info->flags         = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_AUTOMATABLE;
      info->min_value     = 0.0;
      info->max_value     = 1.0;
      info->default_value = 0.0;   /* off */
      strncpy( info->name, "Stereo Skew", CLAP_NAME_SIZE - 1 );
      return true;
   }
   if( self->kind == TW_KIND_SINE || self->kind == TW_KIND_ARP )
      return false;
   if( index == 1 ) {
      info->id            = 1;
      info->flags         = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_AUTOMATABLE;
      info->min_value     = 0.0;
      info->max_value     = 1.0;
      info->default_value = 0.0;
      strncpy( info->name, "Report Block Size", CLAP_NAME_SIZE - 1 );
      return true;
   }
   if( index == 2 ) {
      info->id            = 2;
      info->flags         = CLAP_PARAM_IS_AUTOMATABLE;
      info->min_value     = 0.0;
      info->max_value     = 4.0;
      info->default_value = 0.0;   /* off */
      strncpy( info->name, "Clip Threshold", CLAP_NAME_SIZE - 1 );
      return true;
   }
   return false;
}

static bool tc_params_get_value( const clap_plugin_t *p, clap_id id, double *out )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   if( self->kind == TW_KIND_DUCK ) {
      if( id == 0 ) { *out = self->duckThreshold; return true; }
      if( id == 1 ) { *out = self->duckGain;      return true; }
      return false;
   }
   if( id == 0 ) { *out = self->gain;   return true; }
   if( self->kind == TW_KIND_SPLIT ) return false;
   if( self->kind == TW_KIND_LATENCY ) {
      if( id == 1 ) { *out = (double)self->latency; return true; }
      return false;
   }
   if( self->kind == TW_KIND_SINE && id == 3 ) { *out = self->skew; return true; }
   if( self->kind == TW_KIND_SINE || self->kind == TW_KIND_ARP )
      return false;
   if( id == 1 ) { *out = self->report; return true; }
   if( id == 2 ) { *out = self->clip;   return true; }
   return false;
}

static bool tc_params_value_to_text( const clap_plugin_t *p, clap_id id, double value,
                                     char *out, uint32_t cap )
{
   (void)p;
   (void)id;
   if( cap == 0 )
      return false;
   /* No float formatting: keep the DLL free of stdio. */
   long whole = (long)( value * 100.0 );
   char tmp[32];
   int  n = 0;
   int  neg = whole < 0;
   if( neg ) whole = -whole;
   do { tmp[n++] = (char)( '0' + (int)( whole % 10 ) ); whole /= 10; } while( whole && n < 30 );
   if( neg && n < 31 ) tmp[n++] = '-';
   uint32_t k = 0;
   while( n > 0 && k + 1 < cap ) out[k++] = tmp[--n];
   out[k] = '\0';
   return true;
}

static bool tc_params_text_to_value( const clap_plugin_t *p, clap_id id,
                                     const char *text, double *out )
{
   (void)p; (void)id; (void)text; (void)out;
   return false;
}

/* iPlug2's SetLatency(), with the one habit that matters to a host: it asks
 * for a restart EVERY time, never comparing the new number with the old. See
 * the tw.test.clap.latency header. Callable from any thread the host calls
 * the plugin on (request_restart is [thread-safe]). */
static void tc_latency_request_restart( tw_testclap_t *self )
{
   if( self->host && self->host->request_restart )
      self->host->request_restart( self->host );
}

static void tc_set_latency( tw_testclap_t *self, double value )
{
   double v = value < 0.0 ? 0.0 : value;
   if( v > (double)TW_LAT_MAX )
      v = (double)TW_LAT_MAX;
   self->latency = (uint32_t)( v + 0.5 );   /* stepped: the nearest frame */
   tc_latency_request_restart( self );
}

static void tc_apply_param( tw_testclap_t *self, clap_id id, double value )
{
   if( self->kind == TW_KIND_LATENCY ) {
      if( id == 0 ) self->gain = value;
      if( id == 1 ) tc_set_latency( self, value );
      return;
   }
   if( self->kind == TW_KIND_DUCK ) {
      if( id == 0 ) self->duckThreshold = value;
      if( id == 1 ) self->duckGain      = value;
      return;
   }
   if( id == 0 ) self->gain   = value;
   if( id == 1 ) self->report = value;
   if( id == 2 ) self->clip   = value;
   if( id == 3 ) self->skew   = value;
}

static void tc_apply_events( tw_testclap_t *self, const clap_input_events_t *in )
{
   if( !in || !in->size || !in->get )
      return;
   const uint32_t n = in->size( in );
   for( uint32_t i = 0; i < n; ++i ) {
      const clap_event_header_t *h = in->get( in, i );
      if( !h || h->space_id != CLAP_CORE_EVENT_SPACE_ID )
         continue;
      if( h->type != CLAP_EVENT_PARAM_VALUE )
         continue;
      const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
      tc_apply_param( self, e->param_id, e->value );
   }
}

/* Emit the queued GUI gesture into out_events, bracketed the way a real plugin
 * brackets a knob drag. Called from BOTH routes a plugin has - flush() and
 * process() - because that is the whole point of the fixture. */
static void tc_gui_emit_pending( tw_testclap_t *self, const clap_output_events_t *out )
{
   if( !self->guiPendingEdit || !out || !out->try_push )
      return;
   self->guiPendingEdit = 0;

   clap_event_param_gesture_t g;
   memset( &g, 0, sizeof( g ) );
   g.header.size     = sizeof( g );
   g.header.time     = 0;
   g.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
   g.header.type     = CLAP_EVENT_PARAM_GESTURE_BEGIN;
   g.param_id        = 0;
   out->try_push( out, &g.header );

   clap_event_param_value_t v;
   memset( &v, 0, sizeof( v ) );
   v.header.size     = sizeof( v );
   v.header.time     = 0;
   v.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
   v.header.type     = CLAP_EVENT_PARAM_VALUE;
   v.param_id        = 0;
   v.note_id         = -1;
   v.port_index      = -1;
   v.channel         = -1;
   v.key             = -1;
   v.value           = self->guiPendingValue;
   out->try_push( out, &v.header );

   g.header.type = CLAP_EVENT_PARAM_GESTURE_END;
   out->try_push( out, &g.header );
}

/* clap_host_params::rescan(CLAP_PARAM_RESCAN_VALUES), if the host vends it
 * (QBX-450). */
static void tc_rescan_values( tw_testclap_t *self )
{
   if( !self->host || !self->host->get_extension )
      return;
   const clap_host_params_t *hp =
      (const clap_host_params_t *)self->host->get_extension( self->host, CLAP_EXT_PARAMS );
   if( hp && hp->rescan )
      hp->rescan( self->host, CLAP_PARAM_RESCAN_VALUES );
}

static void tc_params_flush( const clap_plugin_t *p, const clap_input_events_t *in,
                             const clap_output_events_t *out )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   tc_apply_events( self, in );
   tc_gui_emit_pending( self, out );
   if( self->rescanEveryFlush && self->guiShown )
      tc_rescan_values( self );
   if( self->marksDirtyEveryFlush && self->guiShown && self->host &&
       self->host->get_extension ) {
      const clap_host_state_t *hs =
         (const clap_host_state_t *)self->host->get_extension( self->host, CLAP_EXT_STATE );
      if( hs && hs->mark_dirty )
         hs->mark_dirty( self->host );
   }
}

static const clap_plugin_params_t s_params = {
   .count         = tc_params_count,
   .get_info      = tc_params_get_info,
   .get_value     = tc_params_get_value,
   .value_to_text = tc_params_value_to_text,
   .text_to_value = tc_params_text_to_value,
   .flush         = tc_params_flush,
};

/* ----------------------------------------------------------- audio ports */

static uint32_t tc_ports_count( const clap_plugin_t *p, bool is_input )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   if( self->kind == TW_KIND_ARP )
      return 0;                       /* a note effect makes no sound */
   if( self->kind == TW_KIND_SINE )
      return is_input ? 0u : 2u;      /* an instrument: main stereo + aux mono */
   if( self->kind == TW_KIND_SPLIT )
      return is_input ? 1u : 2u;      /* main stereo in; main + aux stereo out */
   if( self->kind == TW_KIND_DUCK )
      return is_input ? 2u : 1u;      /* main + sidechain stereo in; main out */
   return 1;
}

static bool tc_ports_get( const clap_plugin_t *p, uint32_t index, bool is_input,
                          clap_audio_port_info_t *info )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   memset( info, 0, sizeof( *info ) );
   info->in_place_pair = CLAP_INVALID_ID;

   if( self->kind == TW_KIND_ARP )
      return false;

   if( self->kind == TW_KIND_SINE ) {
      if( is_input )
         return false;
      if( index == 0 ) {
         info->id            = 1;
         info->flags         = CLAP_AUDIO_PORT_IS_MAIN;
         info->channel_count = 2;
         info->port_type     = CLAP_PORT_STEREO;
         strncpy( info->name, "Main Out", CLAP_NAME_SIZE - 1 );
         return true;
      }
      if( index == 1 ) {
         /* The AUX out. Nothing consumes it yet (proposal 37 §5.4 routes aux
          * outs to return tracks in P9) — it exists so the descriptor's
          * nOutBuses / outBusChannels have something other than 1 to report,
          * and so a host that mis-sizes its per-port scratch is caught. */
         info->id            = 2;
         info->flags         = 0;
         info->channel_count = 1;
         info->port_type     = CLAP_PORT_MONO;
         strncpy( info->name, "Aux Out", CLAP_NAME_SIZE - 1 );
         return true;
      }
      return false;
   }

   if( self->kind == TW_KIND_DUCK && is_input && index == 1 ) {
      /* The SIDECHAIN: not main, so the plugin's input bus 1. */
      info->id            = 2;
      info->flags         = 0;
      info->channel_count = 2;
      info->port_type     = CLAP_PORT_STEREO;
      strncpy( info->name, "Sidechain", CLAP_NAME_SIZE - 1 );
      return true;
   }
   if( self->kind == TW_KIND_SPLIT && !is_input && index == 1 ) {
      /* The AUX out: not main, so the plugin's bus 1. A copy of the input. */
      info->id            = 2;
      info->flags         = 0;
      info->channel_count = self->monoPorts ? 1 : 2;
      info->port_type     = self->monoPorts ? CLAP_PORT_MONO : CLAP_PORT_STEREO;
      strncpy( info->name, "Aux Out", CLAP_NAME_SIZE - 1 );
      return true;
   }
   if( index != 0 )
      return false;
   info->id            = is_input ? 0 : 1;
   info->flags         = CLAP_AUDIO_PORT_IS_MAIN;
   {
      const int mono = self->monoPorts || ( self->widenPorts && is_input );
      info->channel_count = mono ? 1 : 2;
      info->port_type     = mono ? CLAP_PORT_MONO : CLAP_PORT_STEREO;
   }
   strncpy( info->name, is_input ? "Main In" : "Main Out", CLAP_NAME_SIZE - 1 );
   return true;
}

static const clap_plugin_audio_ports_t s_ports = {
   .count = tc_ports_count,
   .get   = tc_ports_get,
};

/* ------------------------------------------------------------ note ports */

static uint32_t tc_note_ports_count( const clap_plugin_t *p, bool is_input )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   if( self->kind == TW_KIND_SINE )
      return is_input ? 1u : 0u;
   if( self->kind == TW_KIND_ARP )
      return 1u;                      /* one in AND one out */
   return 0u;
}

static bool tc_note_ports_get( const clap_plugin_t *p, uint32_t index, bool is_input,
                               clap_note_port_info_t *info )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   if( index != 0 )
      return false;
   if( self->kind != TW_KIND_SINE && self->kind != TW_KIND_ARP )
      return false;
   if( self->kind == TW_KIND_SINE && !is_input )
      return false;

   memset( info, 0, sizeof( *info ) );
   info->id = is_input ? 0 : 1;
   /* Both dialects offered, CLAP preferred — so the host's negotiation has a
    * real choice to make, and a host that picks MIDI when CLAP is preferred is
    * visible (the fixture then never sees a note_id). */
   info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
   info->preferred_dialect  = CLAP_NOTE_DIALECT_CLAP;
   if( self->midiDialect && is_input ) {
      info->supported_dialects = CLAP_NOTE_DIALECT_MIDI;
      info->preferred_dialect  = CLAP_NOTE_DIALECT_MIDI;
   }
   strncpy( info->name, is_input ? "Note In" : "Note Out", CLAP_NAME_SIZE - 1 );
   return true;
}

static const clap_plugin_note_ports_t s_note_ports = {
   .count = tc_note_ports_count,
   .get   = tc_note_ports_get,
};

/* ----------------------------------------------------------------- tail */

static uint32_t tc_tail_get( const clap_plugin_t *p )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   /* The sine has no envelope, so it stops the instant its last note ends —
    * a zero tail, honestly reported. The effects have none either. */
   (void)self;
   return 0;
}

static const clap_plugin_tail_t s_tail = { .get = tc_tail_get };

/* ----------------------------------------------------------------- state */

static void tc_put_double( uint8_t *p, double v )
{
   /* All targets we build for are little-endian; memcpy keeps it aligned-safe. */
   memcpy( p, &v, sizeof( double ) );
}

static bool tc_write_all( const clap_ostream_t *os, const uint8_t *buf, size_t n )
{
   uint64_t written = 0;
   while( written < n ) {
      int64_t k = os->write( os, buf + written, n - written );
      if( k <= 0 )
         return false;
      written += (uint64_t)k;
   }
   return true;
}

static bool tc_state_save( const clap_plugin_t *p, const clap_ostream_t *os )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;

   if( self->kind == TW_KIND_DUCK ) {
      uint8_t two[16];
      tc_put_double( two,     self->duckThreshold );
      tc_put_double( two + 8, self->duckGain );
      return tc_write_all( os, two, sizeof( two ) );
   }

   if( self->kind == TW_KIND_LATENCY ) {
      uint8_t two[16];
      tc_put_double( two,     self->gain );
      tc_put_double( two + 8, (double)self->latency );
      return tc_write_all( os, two, sizeof( two ) );
   }

   if( self->kind == TW_KIND_SINE ) {
      /* The skew is appended ONLY when it is on, exactly as the gain fixture's
       * clip threshold is: a default instrument's blob stays the 8 bytes every
       * project written before 2026-08-17 carries. */
      uint8_t one[16];
      tc_put_double( one, self->gain );
      if( self->skew == 0.0 )
         return tc_write_all( os, one, 8 );
      tc_put_double( one + 8, self->skew );
      return tc_write_all( os, one, sizeof( one ) );
   }

   if( self->stateLevelOnShow ) {
      uint8_t four[32];
      tc_put_double( four,      self->gain );
      tc_put_double( four + 8,  self->report );
      tc_put_double( four + 16, self->clip );
      tc_put_double( four + 24, self->stateLevel );
      return tc_write_all( os, four, sizeof( four ) );
   }

   uint8_t buf[24];
   tc_put_double( buf,     self->gain );
   tc_put_double( buf + 8, self->report );

   /* The clip threshold is appended ONLY when it is set. A default instance's
    * blob is therefore byte-identical to the pre-36 one, which is what keeps
    * plugin_slot_roundtrip.qxa's exact-base64 assertion true. */
   size_t n = 16;
   if( self->clip != 0.0 ) {
      tc_put_double( buf + 16, self->clip );
      n = 24;
   }
   return tc_write_all( os, buf, n );
}

static bool tc_state_load_blob( const clap_plugin_t *p, const clap_istream_t *is )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;

   if( self->kind == TW_KIND_DUCK ) {
      uint8_t  two[16];
      uint64_t got = 0;
      while( got < sizeof( two ) ) {
         int64_t k = is->read( is, two + got, sizeof( two ) - got );
         if( k <= 0 ) return false;
         got += (uint64_t)k;
      }
      memcpy( &self->duckThreshold, two,     sizeof( double ) );
      memcpy( &self->duckGain,      two + 8, sizeof( double ) );
      return true;
   }

   if( self->kind == TW_KIND_LATENCY ) {
      uint8_t  two[16];
      uint64_t got = 0;
      while( got < sizeof( two ) ) {
         int64_t k = is->read( is, two + got, sizeof( two ) - got );
         if( k <= 0 ) return false;
         got += (uint64_t)k;
      }
      double lat = 0.0;
      memcpy( &self->gain, two,     sizeof( double ) );
      memcpy( &lat,        two + 8, sizeof( double ) );
      tc_set_latency( self, lat );   /* a re-report, as iPlug2's state load */
      return true;
   }

   if( self->kind == TW_KIND_SINE ) {
      uint8_t one[8];
      uint64_t got = 0;
      while( got < sizeof( one ) ) {
         int64_t k = is->read( is, one + got, sizeof( one ) - got );
         if( k <= 0 ) return false;
         got += (uint64_t)k;
      }
      memcpy( &self->gain, one, sizeof( double ) );

      /* The optional second value. A short blob simply leaves the skew off. */
      uint8_t  more[8];
      uint64_t extra = 0;
      while( extra < sizeof( more ) ) {
         int64_t k = is->read( is, more + extra, sizeof( more ) - extra );
         if( k <= 0 ) break;
         extra += (uint64_t)k;
      }
      self->skew = 0.0;
      if( extra == sizeof( more ) )
         memcpy( &self->skew, more, sizeof( double ) );
      return true;
   }

   if( self->stateLevelOnShow ) {
      uint8_t  four[32];
      uint64_t got4 = 0;
      while( got4 < sizeof( four ) ) {
         int64_t k = is->read( is, four + got4, sizeof( four ) - got4 );
         if( k <= 0 ) return false;
         got4 += (uint64_t)k;
      }
      memcpy( &self->gain,       four,      sizeof( double ) );
      memcpy( &self->report,     four + 8,  sizeof( double ) );
      memcpy( &self->clip,       four + 16, sizeof( double ) );
      memcpy( &self->stateLevel, four + 24, sizeof( double ) );
      return true;
   }

   uint8_t  buf[16];
   uint64_t read = 0;
   while( read < sizeof( buf ) ) {
      int64_t n = is->read( is, buf + read, sizeof( buf ) - read );
      if( n <= 0 )
         return false;
      read += (uint64_t)n;
   }
   memcpy( &self->gain,   buf,     sizeof( double ) );
   memcpy( &self->report, buf + 8, sizeof( double ) );

   /* The optional third value. A short blob (every project written before
    * proposal 37) simply leaves the clipper off. */
   uint8_t  extra[8];
   uint64_t got = 0;
   while( got < sizeof( extra ) ) {
      int64_t n = is->read( is, extra + got, sizeof( extra ) - got );
      if( n <= 0 )
         break;
      got += (uint64_t)n;
   }
   self->clip = 0.0;
   if( got == sizeof( extra ) )
      memcpy( &self->clip, extra, sizeof( double ) );
   return true;
}

static bool tc_state_load( const clap_plugin_t *p, const clap_istream_t *is )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   const bool     ok   = tc_state_load_blob( p, is );
   /* tw.test.clap.rescanreset: "my values changed" in answer to the host's
    * own load (QBX-450). */
   if( ok && self->rescanOnHostCall )
      tc_rescan_values( self );
   return ok;
}

static const clap_plugin_state_t s_state = {
   .save = tc_state_save,
   .load = tc_state_load,
};

/* --------------------------------------------------------------- latency */

static uint32_t tc_latency_get( const clap_plugin_t *p )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   return self->latency;
}

/* QBX-369 / QBX-400: an N-frame delay line on the main out, in place. */
static void tc_latency_apply( tw_testclap_t *self, clap_audio_buffer_t *ob,
                              uint32_t frames )
{
   const uint32_t n = self->latency;
   if( !n || !ob || !ob->data32 )
      return;
   for( uint32_t i = 0; i < frames; ++i ) {
      for( uint32_t c = 0; c < ob->channel_count && c < 2; ++c ) {
         float *o = ob->data32[c];
         if( !o || !self->latBuf[c] )
            continue;
         const float d = self->latBuf[c][self->latPos];
         self->latBuf[c][self->latPos] = o[i];
         o[i] = d;
      }
      self->latPos = ( self->latPos + 1u ) % n;
   }
}

/* tw.test.clap.latency: [from, to) of the main out through the ring, in
 * place, at the CURRENT Latency (a parameter event splits the block, so a new
 * value applies from its own frame). Latency 0 hands back the sample just
 * written: an identity. */
static void tc_latency_ring( tw_testclap_t *self, clap_audio_buffer_t *ob,
                             uint32_t from, uint32_t to )
{
   const uint32_t L = self->latency;
   uint32_t       w = self->ringPos;
   for( uint32_t i = from; i < to; ++i ) {
      const uint32_t r = ( w + TW_LAT_RING - L ) % TW_LAT_RING;
      for( uint32_t c = 0; c < ob->channel_count && c < 2; ++c ) {
         float *o = ob->data32[c];
         if( !o || !self->ring[c] )
            continue;
         self->ring[c][w] = o[i];
         o[i]             = self->ring[c][r];
      }
      w = ( w + 1u ) % TW_LAT_RING;
   }
   self->ringPos = w;
}

static const clap_plugin_latency_t s_latency = { .get = tc_latency_get };

/* ------------------------------------------------------------ sine voices */

static double tc_key_to_hz( int key )
{
   return 440.0 * pow( 2.0, ( (double)key - 69.0 ) / 12.0 );
}

static void tc_voices_reset( tw_testclap_t *self )
{
   memset( self->voices, 0, sizeof( self->voices ) );
   self->voiceAge = 0;
}

/* Oldest-steals. Returns the slot a new voice should use. */
static tw_voice_t *tc_voice_alloc( tw_testclap_t *self )
{
   tw_voice_t *oldest = &self->voices[0];
   for( int i = 0; i < TW_SINE_VOICES; ++i ) {
      if( !self->voices[i].active )
         return &self->voices[i];
      if( self->voices[i].age < oldest->age )
         oldest = &self->voices[i];
   }
   return oldest;
}

static void tc_note_on( tw_testclap_t *self, const clap_event_note_t *n )
{
   tw_voice_t *v = tc_voice_alloc( self );
   v->active   = 1;
   v->key      = n->key;
   v->noteId   = n->note_id;
   v->channel  = n->channel;
   v->port     = n->port_index;
   v->velocity = n->velocity;
   v->phase    = 0.0;   /* deterministic: AC5 compares two runs byte for byte */
   v->phaseInc = tc_key_to_hz( n->key ) / self->sampleRate;
   v->age      = ++self->voiceAge;
}

/* Ends every voice matching the event's (note_id, port, channel, key) with the
 * CLAP wildcard rule (-1 matches anything), and reports each one back to the
 * host as CLAP_EVENT_NOTE_END. */
static void tc_note_off( tw_testclap_t *self, const clap_event_note_t *n,
                         const clap_output_events_t *out, uint32_t time )
{
   for( int i = 0; i < TW_SINE_VOICES; ++i ) {
      tw_voice_t *v = &self->voices[i];
      if( !v->active )
         continue;
      if( n->note_id >= 0 && v->noteId != n->note_id ) continue;
      if( n->note_id < 0 ) {
         if( n->key >= 0 && v->key != n->key )             continue;
         if( n->channel >= 0 && v->channel != n->channel ) continue;
         if( n->port_index >= 0 && v->port != n->port_index ) continue;
      }
      v->active = 0;

      if( out && out->try_push ) {
         clap_event_note_t e;
         memset( &e, 0, sizeof( e ) );
         e.header.size     = sizeof( e );
         e.header.time     = time;
         e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
         e.header.type     = CLAP_EVENT_NOTE_END;
         e.note_id         = v->noteId;
         e.port_index      = v->port;
         e.channel         = v->channel;
         e.key             = v->key;
         e.velocity        = 0.0;
         out->try_push( out, &e.header );
      }
   }
}

/* ---------------------------------------------------------------- plugin */

static bool tc_init( const clap_plugin_t *p )
{
   (void)p;
   return true;
}

static void tc_destroy( const clap_plugin_t *p )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   free( self->latBuf[0] );
   free( self->latBuf[1] );
   free( self->ring[0] );
   free( self->ring[1] );
   free( p->plugin_data );
}

/* iPlug2's SetLatency(), reduced to the one line a host can observe. See
 * s_desc_restart. */
static void tc_request_restart_if_asked( tw_testclap_t *self )
{
   if( !self->restartsOnReset || !self->host || !self->host->request_restart )
      return;
   self->host->request_restart( self->host );
}

static bool tc_activate( const clap_plugin_t *p, double sample_rate,
                         uint32_t min_frames, uint32_t max_frames )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   (void)min_frames;
   if( max_frames == 0 )
      return false;
   self->maxFrames  = max_frames;
   self->sampleRate = sample_rate > 0.0 ? sample_rate : 48000.0;
   self->active     = 1;
   tc_request_restart_if_asked( self );
   if( self->rescanOnHostCall )
      tc_rescan_values( self );   /* QBX-450: answers the host's activate() */

   /* tw.test.clap.latency: activation is where CLAP lets a plugin say its
    * latency changed, so it says so on every one, like iPlug2's OnReset(). A
    * host that does not vend clap.latency is not told (and not crashed). */
   if( self->kind == TW_KIND_LATENCY && self->host && self->host->get_extension ) {
      const clap_host_latency_t *hl = (const clap_host_latency_t *)
         self->host->get_extension( self->host, CLAP_EXT_LATENCY );
      if( hl && hl->changed )
         hl->changed( self->host );
   }
   return true;
}

static void tc_deactivate( const clap_plugin_t *p )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   self->active = 0;
}

static bool tc_start_processing( const clap_plugin_t *p )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   self->processing = 1;
   return true;
}

static void tc_stop_processing( const clap_plugin_t *p )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   self->processing = 0;
}

static void tc_reset( const clap_plugin_t *p )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   /* The effects are stateless DSP; the instrument and the arp are not, and
    * their reset must be TOTAL for the determinism gate to mean anything. */
   tc_voices_reset( self );
   self->nHeld         = 0;
   self->arpFrame      = 0;
   self->arpOffPending = 0;
   self->arpOffAt      = 0;
   self->arpNextId     = 0;
   self->duckSince     = TW_DUCK_HOLD + 1u;   /* the gate starts open */
   self->tailEnv[0]    = 0.0f;
   self->tailEnv[1]    = 0.0f;
   self->latPos        = 0;
   for( int c = 0; c < 2; ++c )
      if( self->latBuf[c] )
         memset( self->latBuf[c], 0, (size_t)self->latency * sizeof( float ) );
   tc_request_restart_if_asked( self );
   if( self->rescanOnHostCall )
      tc_rescan_values( self );   /* QBX-450: answers the host's reset() */

   /* tw.test.clap.latency: an empty line, and the re-report every reset makes
    * (the restart livelock's trigger, trap T1). */
   if( self->kind == TW_KIND_LATENCY ) {
      self->ringPos = 0;
      for( int c = 0; c < 2; ++c )
         if( self->ring[c] )
            memset( self->ring[c], 0, (size_t)TW_LAT_RING * sizeof( float ) );
      tc_latency_request_restart( self );
   }
}

/* --- the effects: render [from, to) with the current parameters ----------- */

static void tc_render_effect( tw_testclap_t *self, const clap_audio_buffer_t *ib,
                              clap_audio_buffer_t *ob, uint32_t from, uint32_t to,
                              uint32_t framesCount )
{
   const int   report = self->report >= 0.5;
   /* tw.test.clap.statelevel: the saved non-parameter level rides on the gain
    * (QBX-435). Exactly 1 for every other id, so nothing else moves. */
   const float g      = self->stateLevelOnShow ? (float)( self->gain * self->stateLevel )
                                               : (float)self->gain;
   const float th     = (float)self->clip;

   for( uint32_t c = 0; c < ob->channel_count; ++c ) {
      float *o = ob->data32[c];
      if( !o )
         continue;
      if( report ) {
         for( uint32_t i = from; i < to; ++i )
            o[i] = (float)framesCount;
         continue;
      }
      const float *in = ( c < ib->channel_count ) ? ib->data32[c] : NULL;
      /* tw.test.clap.widen: every output reads the one input, the second at
       * half level (QBX-226). */
      if( self->widenPorts && ib->channel_count > 0 ) {
         const float *in0 = ib->data32[0];
         const float  gw  = c == 0 ? g : g * 0.5f;
         if( !in0 ) {
            memset( o + from, 0, (size_t)( to - from ) * sizeof( float ) );
            continue;
         }
         for( uint32_t i = from; i < to; ++i )
            o[i] = in0[i] * gw;
         continue;
      }
      if( !in ) {
         memset( o + from, 0, (size_t)( to - from ) * sizeof( float ) );
         continue;
      }
      if( !self->kind || self->kind == TW_KIND_GAIN || self->kind == TW_KIND_SPLIT ||
          self->kind == TW_KIND_LATENCY ) {
         for( uint32_t i = from; i < to; ++i )
            o[i] = in[i] * g;
      } else if( c == 0 && ib->channel_count > 1 && ib->data32[1] ) {
         /* The cross-channel term (see the header comment): channel 0 mixes in
          * HALF of itself plus ALL of channel 1, every other channel is halved. */
         const float *in1 = ib->data32[1];
         for( uint32_t i = from; i < to; ++i )
            o[i] = ( in[i] * 0.5f + in1[i] ) * g;
      } else {
         for( uint32_t i = from; i < to; ++i )
            o[i] = in[i] * 0.5f * g;
      }

      /* The clipper runs AFTER the gain — which is the whole point of it. */
      if( th > 0.0f ) {
         for( uint32_t i = from; i < to; ++i ) {
            if( o[i] > th )       o[i] = th;
            else if( o[i] < -th ) o[i] = -th;
         }
      }
   }
}

static clap_process_status tc_process_effect( tw_testclap_t *self,
                                              const clap_process_t *proc )
{
   if( !proc->audio_inputs || !proc->audio_outputs )
      return CLAP_PROCESS_ERROR;
   if( proc->audio_inputs_count < 1 || proc->audio_outputs_count < 1 )
      return CLAP_PROCESS_ERROR;

   const clap_audio_buffer_t *ib = &proc->audio_inputs[0];
   clap_audio_buffer_t       *ob = &proc->audio_outputs[0];
   if( !ib->data32 || !ob->data32 )
      return CLAP_PROCESS_ERROR;

   const uint32_t n  = proc->frames_count;
   const clap_input_events_t *in = proc->in_events;
   const uint32_t nev = ( in && in->size && in->get ) ? in->size( in ) : 0;

   /* Render in SEGMENTS split at each parameter event, so a value applies from
    * exactly its own frame (proposal 37 AC2). With no event, or with every event
    * at time 0 (the pre-36 parameter ring), this is one segment and exactly the
    * arithmetic M1 had — which is why the effect goldens do not move. */
   uint32_t pos = 0;
   for( uint32_t i = 0; i < nev; ++i ) {
      const clap_event_header_t *h = in->get( in, i );
      if( !h || h->space_id != CLAP_CORE_EVENT_SPACE_ID )
         continue;
      if( h->type != CLAP_EVENT_PARAM_VALUE )
         continue;
      uint32_t t = h->time < n ? h->time : n;
      if( t > pos ) {
         tc_render_effect( self, ib, ob, pos, t, n );
         if( self->kind == TW_KIND_LATENCY )
            tc_latency_ring( self, ob, pos, t );
         pos = t;
      }
      const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
      tc_apply_param( self, e->param_id, e->value );
   }
   if( pos < n ) {
      tc_render_effect( self, ib, ob, pos, n, n );
      if( self->kind == TW_KIND_LATENCY )
         tc_latency_ring( self, ob, pos, n );
   }

   return CLAP_PROCESS_CONTINUE;
}

/* --- the instrument ------------------------------------------------------- */

static void tc_render_sine( tw_testclap_t *self, clap_audio_buffer_t *main,
                            clap_audio_buffer_t *aux, uint32_t from, uint32_t to )
{
   const float g = (float)self->gain;
   /* Channels 1.. of the MAIN out at half amplitude when the skew is on. Closed
    * form on purpose: the level relation between the channels is exactly 2, at
    * every sample, so a file assertion measures a ratio and not a texture. */
   const float r = self->skew >= 0.5 ? 0.5f : 1.0f;
   for( uint32_t i = from; i < to; ++i ) {
      double sum = 0.0;
      for( int vi = 0; vi < TW_SINE_VOICES; ++vi ) {
         tw_voice_t *v = &self->voices[vi];
         if( !v->active )
            continue;
         sum += v->velocity * sin( 2.0 * TW_PI * v->phase );
         v->phase += v->phaseInc;
         if( v->phase >= 1.0 )
            v->phase -= floor( v->phase );
      }
      const float s = (float)sum * g;
      if( main && main->data32 )
         for( uint32_t c = 0; c < main->channel_count; ++c )
            if( main->data32[c] ) main->data32[c][i] = c == 0 ? s : s * r;
      /* The aux carries the same signal at -6 dB, so a multi-out gate can tell
       * the two buses apart without needing two different notes. */
      if( aux && aux->data32 && aux->channel_count > 0 && aux->data32[0] )
         aux->data32[0][i] = s * 0.5f;
   }
}

static clap_process_status tc_process_sine( tw_testclap_t *self,
                                            const clap_process_t *proc )
{
   if( !proc->audio_outputs || proc->audio_outputs_count < 1 )
      return CLAP_PROCESS_ERROR;

   clap_audio_buffer_t *main = &proc->audio_outputs[0];
   clap_audio_buffer_t *aux  = proc->audio_outputs_count > 1
                                   ? &proc->audio_outputs[1] : NULL;

   const uint32_t n  = proc->frames_count;
   const clap_input_events_t  *in  = proc->in_events;
   const clap_output_events_t *out = proc->out_events;
   const uint32_t nev = ( in && in->size && in->get ) ? in->size( in ) : 0;

   uint32_t pos = 0;
   for( uint32_t i = 0; i < nev; ++i ) {
      const clap_event_header_t *h = in->get( in, i );
      if( !h || h->space_id != CLAP_CORE_EVENT_SPACE_ID )
         continue;
      if( h->type != CLAP_EVENT_NOTE_ON && h->type != CLAP_EVENT_NOTE_OFF &&
          h->type != CLAP_EVENT_NOTE_CHOKE && h->type != CLAP_EVENT_PARAM_VALUE &&
          !( h->type == CLAP_EVENT_MIDI && self->midiDialect ) )
         continue;

      uint32_t t = h->time < n ? h->time : n;
      if( t > pos ) {
         tc_render_sine( self, main, aux, pos, t );
         pos = t;
      }

      if( h->type == CLAP_EVENT_PARAM_VALUE ) {
         const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
         tc_apply_param( self, e->param_id, e->value );
         continue;
      }

      if( h->type == CLAP_EVENT_MIDI ) {
         /* MIDI 1.0, decoded as a synth would (see s_desc_sine_midi). */
         const clap_event_midi_t *me = (const clap_event_midi_t *)h;
         const uint8_t st = me->data[0] & 0xF0;
         if( st != 0x80 && st != 0x90 )
            continue;
         clap_event_note_t n;
         memset( &n, 0, sizeof( n ) );
         n.note_id    = -1;
         n.port_index = (int16_t)me->port_index;
         n.channel    = (int16_t)( me->data[0] & 0x0F );
         n.key        = (int16_t)( me->data[1] & 0x7F );
         n.velocity   = (double)( me->data[2] & 0x7F ) / 127.0;
         if( st == 0x90 && me->data[2] != 0 )
            tc_note_on( self, &n );
         else
            tc_note_off( self, &n, out, t );   /* 0x8n, and 0x9n k 0 */
         continue;
      }

      const clap_event_note_t *ne = (const clap_event_note_t *)h;
      if( h->type == CLAP_EVENT_NOTE_ON ) {
         /* A wildcard note-on has lost the note's identity; a host that
          * forwards one to an instrument is broken, and failing loudly beats
          * inventing a pitch. */
         if( ne->key < 0 )
            return CLAP_PROCESS_ERROR;
         tc_note_on( self, ne );
      } else {
         tc_note_off( self, ne, out, t );
      }
   }
   if( pos < n )
      tc_render_sine( self, main, aux, pos, n );

   return CLAP_PROCESS_CONTINUE;
}

/* --- the arpeggiator ------------------------------------------------------ */

static void tc_arp_push( const clap_output_events_t *out, uint16_t type, uint32_t time,
                         int key, int16_t chan, int32_t noteId )
{
   if( !out || !out->try_push )
      return;
   clap_event_note_t e;
   memset( &e, 0, sizeof( e ) );
   e.header.size     = sizeof( e );
   e.header.time     = time;
   e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
   e.header.type     = type;
   e.note_id         = noteId;
   e.port_index      = 0;
   e.channel         = chan;
   e.key             = (int16_t)key;
   e.velocity        = type == CLAP_EVENT_NOTE_ON ? 0.8 : 0.0;
   out->try_push( out, &e.header );
}

static void tc_arp_hold( tw_testclap_t *self, int key, int16_t chan )
{
   for( int i = 0; i < self->nHeld; ++i )
      if( self->heldKeys[i] == key )
         return;
   if( self->nHeld >= TW_SINE_VOICES )
      return;
   self->heldKeys[self->nHeld]  = key;
   self->heldChans[self->nHeld] = chan;
   ++self->nHeld;
}

static void tc_arp_release( tw_testclap_t *self, int key )
{
   for( int i = 0; i < self->nHeld; ++i ) {
      if( self->heldKeys[i] != key && key >= 0 )
         continue;
      for( int j = i; j + 1 < self->nHeld; ++j ) {
         self->heldKeys[j]  = self->heldKeys[j + 1];
         self->heldChans[j] = self->heldChans[j + 1];
      }
      --self->nHeld;
      return;
   }
}

static clap_process_status tc_process_arp( tw_testclap_t *self,
                                           const clap_process_t *proc )
{
   const uint32_t n = proc->frames_count;
   const clap_input_events_t  *in  = proc->in_events;
   const clap_output_events_t *out = proc->out_events;
   const uint32_t nev = ( in && in->size && in->get ) ? in->size( in ) : 0;

   uint32_t ev = 0;
   for( uint32_t i = 0; i < n; ++i ) {
      /* Apply every input event whose frame has arrived, BEFORE the grid check
       * for that frame — so a key pressed at offset 0 of a block that starts on
       * a grid boundary produces a note there, deterministically. */
      while( ev < nev ) {
         const clap_event_header_t *h = in->get( in, ev );
         if( !h ) { ++ev; continue; }
         if( h->time > i )
            break;
         ++ev;
         if( h->space_id != CLAP_CORE_EVENT_SPACE_ID )
            continue;
         if( h->type == CLAP_EVENT_NOTE_ON ) {
            const clap_event_note_t *ne = (const clap_event_note_t *)h;
            tc_arp_hold( self, ne->key, ne->channel );
         } else if( h->type == CLAP_EVENT_NOTE_OFF ) {
            const clap_event_note_t *ne = (const clap_event_note_t *)h;
            tc_arp_release( self, ne->key );
         }
      }

      /* The scheduled gate close. */
      if( self->arpOffPending && self->arpFrame == self->arpOffAt ) {
         tc_arp_push( out, CLAP_EVENT_NOTE_OFF, i, self->arpOffKey,
                      self->arpOffChan, self->arpOffId );
         self->arpOffPending = 0;
      }

      /* The grid. Absolute frames since reset, so the emission pattern does not
       * depend on how the host chunks the block. */
      if( ( self->arpFrame % TW_ARP_GRID ) == 0 && self->nHeld > 0 &&
          !self->arpOffPending ) {
         const int     step = (int)( ( self->arpFrame / TW_ARP_GRID ) % (uint64_t)self->nHeld );
         const int     key  = self->heldKeys[step];
         const int16_t chan = self->heldChans[step];
         const int32_t id   = self->arpNextId++;
         tc_arp_push( out, CLAP_EVENT_NOTE_ON, i, key, chan, id );
         self->arpOffPending = 1;
         self->arpOffAt      = self->arpFrame + TW_ARP_GATE;
         self->arpOffKey     = key;
         self->arpOffChan    = chan;
         self->arpOffId      = id;
      }

      ++self->arpFrame;
   }

   /* Anything the host placed past the end of the block still belongs here. */
   for( ; ev < nev; ++ev ) {
      const clap_event_header_t *h = in->get( in, ev );
      if( !h || h->space_id != CLAP_CORE_EVENT_SPACE_ID )
         continue;
      if( h->type == CLAP_EVENT_NOTE_ON )
         tc_arp_hold( self, ( (const clap_event_note_t *)h )->key,
                      ( (const clap_event_note_t *)h )->channel );
      else if( h->type == CLAP_EVENT_NOTE_OFF )
         tc_arp_release( self, ( (const clap_event_note_t *)h )->key );
   }

   return CLAP_PROCESS_CONTINUE;
}

/* tw.test.clap.duck: the keyed hard gate (see the header). Parameter events
 * apply from their own frame. A missing sidechain buffer is read as silence:
 * the gate then never closes, so the plugin is an identity. */
static clap_process_status tc_process_duck( tw_testclap_t *self,
                                            const clap_process_t *proc )
{
   if( !proc->audio_inputs || !proc->audio_outputs ||
       proc->audio_inputs_count < 1 || proc->audio_outputs_count < 1 )
      return CLAP_PROCESS_ERROR;
   const clap_audio_buffer_t *ib = &proc->audio_inputs[0];
   const clap_audio_buffer_t *kb =
      proc->audio_inputs_count > 1 ? &proc->audio_inputs[1] : NULL;
   clap_audio_buffer_t *ob = &proc->audio_outputs[0];
   if( !ib->data32 || !ob->data32 )
      return CLAP_PROCESS_ERROR;

   const uint32_t n   = proc->frames_count;
   const clap_input_events_t *in = proc->in_events;
   const uint32_t nev = ( in && in->size && in->get ) ? in->size( in ) : 0;
   uint32_t ev = 0;

   for( uint32_t i = 0; i < n; ++i ) {
      while( ev < nev ) {
         const clap_event_header_t *h = in->get( in, ev );
         if( h && h->time > i ) break;
         ++ev;
         if( h && h->space_id == CLAP_CORE_EVENT_SPACE_ID &&
             h->type == CLAP_EVENT_PARAM_VALUE ) {
            const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
            tc_apply_param( self, e->param_id, e->value );
         }
      }
      int hit = 0;
      if( kb && kb->data32 ) {
         for( uint32_t c = 0; c < kb->channel_count && !hit; ++c ) {
            const float *k = kb->data32[c];
            if( k && fabs( (double)k[i] ) > self->duckThreshold )
               hit = 1;
         }
      }
      if( hit )
         self->duckSince = 0;
      else if( self->duckSince <= TW_DUCK_HOLD )
         ++self->duckSince;
      const int   on = self->duckSince <= TW_DUCK_HOLD;
      const float g  = (float)self->duckGain;
      for( uint32_t c = 0; c < ob->channel_count; ++c ) {
         float *o = ob->data32[c];
         if( !o )
            continue;
         const float *x = c < ib->channel_count ? ib->data32[c] : NULL;
         const float  v = x ? x[i] : 0.0f;
         o[i] = on ? v * g : v;
      }
   }
   return CLAP_PROCESS_CONTINUE;
}

static clap_process_status tc_process( const clap_plugin_t *p, const clap_process_t *proc )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;

   if( !proc )
      return CLAP_PROCESS_ERROR;
   /* The whole point of the fixture: a host that forgets to chunk is caught. */
   if( proc->frames_count > self->maxFrames )
      return CLAP_PROCESS_ERROR;

   /* The second route a GUI edit can leave by. Nothing is emitted unless a
    * gesture is queued, so the effect kinds are bit-for-bit unchanged. */
   tc_gui_emit_pending( self, proc->out_events );

   if( self->kind == TW_KIND_SINE )
      return tc_process_sine( self, proc );
   if( self->kind == TW_KIND_ARP )
      return tc_process_arp( self, proc );
   if( self->kind == TW_KIND_DUCK )
      return tc_process_duck( self, proc );
   if( self->kind == TW_KIND_SPLIT ) {
      /* The aux is written FIRST and from the input alone, so it is a copy
       * whatever the main path's parameters do. A host that hands the aux
       * port no buffer (an unrouted bus gets scratch, never nothing) is a
       * host bug and fails loudly. */
      if( proc->audio_outputs_count > 1 && proc->audio_inputs_count > 0 ) {
         const clap_audio_buffer_t *ib  = &proc->audio_inputs[0];
         clap_audio_buffer_t       *aux = &proc->audio_outputs[1];
         if( !aux->data32 || !ib->data32 )
            return CLAP_PROCESS_ERROR;
         for( uint32_t c = 0; c < aux->channel_count; ++c ) {
            float       *o  = aux->data32[c];
            const float *in = c < ib->channel_count ? ib->data32[c] : NULL;
            if( !o )
               continue;
            if( in )
               memcpy( o, in, (size_t)proc->frames_count * sizeof( float ) );
            else
               memset( o, 0, (size_t)proc->frames_count * sizeof( float ) );
         }
      }
      /* The main out is the gain effect's arithmetic with MainLevel as the
       * gain: same segmenting, same params, same blob. */
      const clap_process_status st = tc_process_effect( self, proc );
      /* splittail: that product, run through the decaying envelope. */
      if( self->tailMain && st != CLAP_PROCESS_ERROR && proc->audio_outputs_count > 0 ) {
         clap_audio_buffer_t *ob = &proc->audio_outputs[0];
         for( uint32_t c = 0; c < ob->channel_count && c < 2; ++c ) {
            float *o = ob->data32 ? ob->data32[c] : NULL;
            if( !o )
               continue;
            float e = self->tailEnv[c];
            for( uint32_t i = 0; i < proc->frames_count; ++i ) {
               const float a = fabsf( o[i] );
               e    = e * TW_TAIL_DECAY;
               e    = a > e ? a : e;
               o[i] = e;
            }
            self->tailEnv[c] = e;
         }
      }
      return st;
   }
   {
      const clap_process_status st = tc_process_effect( self, proc );
      /* tw.test.clap.gain's env-var line (QBX-400). The latency fixture ran
       * its own ring inside tc_process_effect, segment by segment. */
      if( st != CLAP_PROCESS_ERROR && self->kind != TW_KIND_LATENCY && self->latency &&
          proc->audio_outputs_count > 0 )
         tc_latency_apply( self, &proc->audio_outputs[0], proc->frames_count );
      return st;
   }
}

/* ------------------------------------------------------------------- gui */

/* The api this build embeds with. The fixture claims exactly one, so a host
 * that offers a handle tagged for a different platform is refused rather than
 * silently accepted. */
#if defined( _WIN32 )
#define TW_GUI_API CLAP_WINDOW_API_WIN32
#elif defined( __APPLE__ )
#define TW_GUI_API CLAP_WINDOW_API_COCOA
#else
#define TW_GUI_API CLAP_WINDOW_API_X11
#endif

static bool tc_gui_is_api_supported( const clap_plugin_t *p, const char *api,
                                     bool is_floating )
{
   (void)p;
   /* Both forms, so the D1 floating rung has something to exercise. */
   (void)is_floating;
   return api && !strcmp( api, TW_GUI_API );
}

static bool tc_gui_get_preferred_api( const clap_plugin_t *p, const char **api,
                                      bool *is_floating )
{
   (void)p;
   if( !api || !is_floating )
      return false;
   *api         = TW_GUI_API;
   *is_floating = false;
   return true;
}

static bool tc_gui_create( const clap_plugin_t *p, const char *api, bool is_floating )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   if( !self->hasGui || self->guiCreated )
      return false;
   if( !api || strcmp( api, TW_GUI_API ) )
      return false;
   self->guiCreated  = 1;
   self->guiFloating = is_floating ? 1 : 0;
   self->guiParented = 0;
   self->guiShown    = 0;
   self->guiW        = 320;
   self->guiH        = 240;
   return true;
}

static void tc_gui_destroy( const clap_plugin_t *p )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   self->guiCreated = 0;
   self->guiShown   = 0;
}

static bool tc_gui_set_scale( const clap_plugin_t *p, double scale )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   self->guiScale = scale;
   return true;
}

static bool tc_gui_get_size( const clap_plugin_t *p, uint32_t *w, uint32_t *h )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   if( !self->guiCreated || !w || !h )
      return false;
   /* TRUE with a zero, not false: that is what the iPlug2 editors do - they
    * report their editor size, and it has become 0 - and it is the harder case
    * for a host, which cannot tell it from an answer by its return value. */
   if( self->zeroOnReattach && self->guiParented && self->guiAttaches >= 2 ) {
      *w = 0;
      *h = 0;
      return true;
   }
   *w = self->guiW;
   *h = self->guiH;
   return true;
}

static bool tc_gui_can_resize( const clap_plugin_t *p )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   return !self->zeroOnReattach;
}

static bool tc_gui_get_resize_hints( const clap_plugin_t *p, clap_gui_resize_hints_t *hints )
{
   (void)p;
   (void)hints;
   return false;
}

/* Rounds DOWN to a multiple of 16, minimum 16. A closed form, so a host test
 * can tell "constrain() asked the plugin" from "constrain() passed the value
 * through". */
static bool tc_gui_adjust_size( const clap_plugin_t *p, uint32_t *w, uint32_t *h )
{
   (void)p;
   if( !w || !h )
      return false;
   *w = ( *w / 16 ) * 16;
   *h = ( *h / 16 ) * 16;
   if( *w < 16 ) *w = 16;
   if( *h < 16 ) *h = 16;
   return true;
}

static bool tc_gui_set_size( const clap_plugin_t *p, uint32_t w, uint32_t h )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   if( !self->guiCreated || self->guiFloating )
      return false;
   self->guiW = w;
   self->guiH = h;
   /* A knob move with NO request_flush: it reaches the host through
    * process(), or through the poll's unasked flush of a processing
    * instance (QBX-226). */
   self->guiPendingEdit  = 1;
   self->guiPendingValue = 0.75;
   return true;
}

static bool tc_gui_set_parent( const clap_plugin_t *p, const clap_window_t *win )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   if( !self->guiCreated || self->guiFloating || !win )
      return false;
   if( !win->api || strcmp( win->api, TW_GUI_API ) )
      return false;
   /* No SetParent, no XReparentWindow: there is no window. Recording that the
    * host got this far is the assertion. */
   self->guiParented = 1;
   ++self->guiAttaches;
   return true;
}

static bool tc_gui_set_transient( const clap_plugin_t *p, const clap_window_t *win )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   if( !self->guiCreated || !self->guiFloating )
      return false;
   self->guiParented = win ? 1 : 0;
   return true;
}

static void tc_gui_suggest_title( const clap_plugin_t *p, const char *title )
{
   (void)p;
   (void)title;
}

static bool tc_gui_show( const clap_plugin_t *p )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   if( !self->guiCreated )
      return false;
   self->guiShown = 1;

   /* tw.test.clap.restart opens a window and turns NO knob: its case measures
    * how the host answers a restart, and a parameter edit invalidates the
    * render path on its own. */
   if( self->restartsOnReset || self->zeroOnReattach )
      return true;

   /* tw.test.clap.rescanlevel: a preset picked in the plugin's own browser
    * moves a PARAMETER inside the plugin, and the host is told only "re-read
    * the values" (QBX-450): no out-event, no request_flush. */
   if( self->rescanLevelOnShow ) {
      self->gain = 2.5;
      tc_rescan_values( self );
      return true;
   }
   /* rescanloop / rescanreset: show() changes nothing. */
   if( self->rescanEveryFlush || self->rescanOnHostCall )
      return true;

   /* tw.test.clap.statelevel: the SOUND changes through saved state that is
    * not a parameter - a preset picked in the plugin's own browser - and the
    * host is told the only way CLAP has, mark_dirty() (QBX-435). The level is
    * applied first, as a real plugin's DSP follows its own GUI at once. */
   if( self->stateLevelOnShow ) {
      self->stateLevel = 2.5;
      if( self->host && self->host->get_extension ) {
         const clap_host_state_t *hs =
            (const clap_host_state_t *)self->host->get_extension( self->host, CLAP_EXT_STATE );
         if( hs && hs->mark_dirty )
            hs->mark_dirty( self->host );
      }
      return true;
   }

   /* tw.test.clap.dirty: state the host saves changed, and no parameter did.
    * A host that does not vend clap.host-state cannot be told, which is what
    * the case built on this fixture sees on a host without the extension. */
   if( self->marksDirtyOnShow ) {
      if( self->host && self->host->get_extension ) {
         const clap_host_state_t *hs =
            (const clap_host_state_t *)self->host->get_extension( self->host, CLAP_EXT_STATE );
         if( hs && hs->mark_dirty )
            hs->mark_dirty( self->host );
      }
      return true;
   }

   /* Stand in for the user turning the Gain knob. The value is applied
    * INTERNALLY first, exactly as a real plugin does - its DSP follows its own
    * GUI without asking the host - and only then offered to the host. */
   self->gain            = 2.5;
   self->guiPendingEdit  = 1;
   self->guiPendingValue = 2.5;

   if( self->host && self->host->get_extension ) {
      const clap_host_params_t *hp =
         (const clap_host_params_t *)self->host->get_extension( self->host, CLAP_EXT_PARAMS );
      /* tw.test.clap.guiproc: iPlug2's FlushParamsIfNeeded() - a processing
       * plugin waits for process() to carry the edit out (QBX-226). */
      if( hp && hp->request_flush && !( self->flushOnlyIdle && self->processing ) )
         hp->request_flush( self->host );

      const clap_host_gui_t *hg =
         (const clap_host_gui_t *)self->host->get_extension( self->host, CLAP_EXT_GUI );
      if( hg && hg->request_resize )
         hg->request_resize( self->host, 300, 200 );
   }
   return true;
}

static bool tc_gui_hide( const clap_plugin_t *p )
{
   tw_testclap_t *self = (tw_testclap_t *)p->plugin_data;
   self->guiShown = 0;
   /* tw.test.clap.statetoggle: the change is undone, and said so (QBX-435). */
   if( self->revertsOnHide ) {
      self->stateLevel = 1.0;
      if( self->host && self->host->get_extension ) {
         const clap_host_state_t *hs =
            (const clap_host_state_t *)self->host->get_extension( self->host, CLAP_EXT_STATE );
         if( hs && hs->mark_dirty )
            hs->mark_dirty( self->host );
      }
   }
   return true;
}

static const clap_plugin_gui_t s_gui = {
   .is_api_supported  = tc_gui_is_api_supported,
   .get_preferred_api = tc_gui_get_preferred_api,
   .create            = tc_gui_create,
   .destroy           = tc_gui_destroy,
   .set_scale         = tc_gui_set_scale,
   .get_size          = tc_gui_get_size,
   .can_resize        = tc_gui_can_resize,
   .get_resize_hints  = tc_gui_get_resize_hints,
   .adjust_size       = tc_gui_adjust_size,
   .set_size          = tc_gui_set_size,
   .set_parent        = tc_gui_set_parent,
   .set_transient     = tc_gui_set_transient,
   .suggest_title     = tc_gui_suggest_title,
   .show              = tc_gui_show,
   .hide              = tc_gui_hide,
};

static const void *tc_get_extension( const clap_plugin_t *p, const char *id )
{
   const tw_testclap_t *self = (const tw_testclap_t *)p->plugin_data;
   if( !strcmp( id, CLAP_EXT_GUI ) && self->hasGui )                      return &s_gui;
   if( !strcmp( id, CLAP_EXT_AUDIO_PORTS ) && self->kind != TW_KIND_ARP ) return &s_ports;
   if( !strcmp( id, CLAP_EXT_PARAMS ) && self->kind != TW_KIND_ARP )      return &s_params;
   if( !strcmp( id, CLAP_EXT_STATE ) && self->kind != TW_KIND_ARP )       return &s_state;
   if( !strcmp( id, CLAP_EXT_LATENCY ) )     return &s_latency;
   if( !strcmp( id, CLAP_EXT_TAIL ) )        return &s_tail;
   if( !strcmp( id, CLAP_EXT_NOTE_PORTS ) &&
       ( self->kind == TW_KIND_SINE || self->kind == TW_KIND_ARP ) )
      return &s_note_ports;
   return NULL;
}

static void tc_on_main_thread( const clap_plugin_t *p )
{
   (void)p;
}

/* --------------------------------------------------------------- factory */

static uint32_t tc_factory_count( const clap_plugin_factory_t *f )
{
   (void)f;
   return 23;
}

static const clap_plugin_descriptor_t *
tc_factory_descriptor( const clap_plugin_factory_t *f, uint32_t index )
{
   (void)f;
   if( index == 0 ) return &s_desc;
   if( index == 1 ) return &s_desc_skew;
   if( index == 2 ) return &s_desc_sine;
   if( index == 3 ) return &s_desc_arp;
   if( index == 4 ) return &s_desc_gui;
   if( index == 5 ) return &s_desc_restart;
   if( index == 6 ) return &s_desc_reopen;
   if( index == 7 ) return &s_desc_split;
   if( index == 8 ) return &s_desc_monosplit;
   if( index == 9 ) return &s_desc_duck;
   if( index == 10 ) return &s_desc_splittail;
   if( index == 11 ) return &s_desc_dirty;
   if( index == 12 ) return &s_desc_sine_midi;
   if( index == 13 ) return &s_desc_latency;
   if( index == 14 ) return &s_desc_monogain;
   if( index == 15 ) return &s_desc_widen;
   if( index == 16 ) return &s_desc_guiproc;
   if( index == 17 ) return &s_desc_statelevel;
   if( index == 18 ) return &s_desc_statetoggle;
   if( index == 19 ) return &s_desc_dirtyloop;
   if( index == 20 ) return &s_desc_rescanlevel;
   if( index == 21 ) return &s_desc_rescanloop;
   if( index == 22 ) return &s_desc_rescanreset;
   return NULL;
}

static const clap_plugin_t *tc_factory_create( const clap_plugin_factory_t *f,
                                               const clap_host_t          *host,
                                               const char                 *id )
{
   (void)f;
   if( !id )
      return NULL;

   int kind;
   const clap_plugin_descriptor_t *desc;
   if( !strcmp( id, TW_TESTCLAP_ID ) )           { kind = TW_KIND_GAIN; desc = &s_desc; }
   else if( !strcmp( id, TW_TESTCLAP_SKEW_ID ) ) { kind = TW_KIND_SKEW; desc = &s_desc_skew; }
   else if( !strcmp( id, TW_TESTCLAP_SINE_ID ) ) { kind = TW_KIND_SINE; desc = &s_desc_sine; }
   /* The MIDI-dialect sine is the sine with one habit (QBX-341). */
   else if( !strcmp( id, TW_TESTCLAP_SINE_MIDI_ID ) )
                                                 { kind = TW_KIND_SINE; desc = &s_desc_sine_midi; }
   else if( !strcmp( id, TW_TESTCLAP_ARP_ID ) )  { kind = TW_KIND_ARP;  desc = &s_desc_arp; }
   else if( !strcmp( id, TW_TESTCLAP_SPLIT_ID ) ) { kind = TW_KIND_SPLIT; desc = &s_desc_split; }
   else if( !strcmp( id, TW_TESTCLAP_MONOSPLIT_ID ) )
                                                 { kind = TW_KIND_SPLIT; desc = &s_desc_monosplit; }
   else if( !strcmp( id, TW_TESTCLAP_DUCK_ID ) )  { kind = TW_KIND_DUCK; desc = &s_desc_duck; }
   else if( !strcmp( id, TW_TESTCLAP_SPLITTAIL_ID ) )
                                                 { kind = TW_KIND_SPLIT; desc = &s_desc_splittail; }
   else if( !strcmp( id, TW_TESTCLAP_LATENCY_ID ) )
                                                 { kind = TW_KIND_LATENCY; desc = &s_desc_latency; }
   /* GUI behaves as GAIN in every respect that is not the gui extension - same
    * params, same ports, same DSP - so it reuses the kind rather than adding a
    * fifth branch to every switch in the file. hasGui is the only difference. */
   else if( !strcmp( id, TW_TESTCLAP_GUI_ID ) )  { kind = TW_KIND_GAIN; desc = &s_desc_gui; }
   /* And RESTART is GUI plus one habit, for the same reason again. */
   else if( !strcmp( id, TW_TESTCLAP_RESTART_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_restart; }
   /* And REOPEN is GUI with a size that goes missing. */
   else if( !strcmp( id, TW_TESTCLAP_REOPEN_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_reopen; }
   /* And DIRTY is GUI that marks its state dirty when shown. */
   else if( !strcmp( id, TW_TESTCLAP_DIRTY_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_dirty; }
   /* QBX-226: the gain with other ports, and GUI with iPlug2's flush habit. */
   else if( !strcmp( id, TW_TESTCLAP_MONOGAIN_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_monogain; }
   else if( !strcmp( id, TW_TESTCLAP_WIDEN_ID ) ) { kind = TW_KIND_GAIN; desc = &s_desc_widen; }
   else if( !strcmp( id, TW_TESTCLAP_GUIPROC_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_guiproc; }
   else if( !strcmp( id, TW_TESTCLAP_STATELEVEL_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_statelevel; }
   else if( !strcmp( id, TW_TESTCLAP_STATETOGGLE_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_statetoggle; }
   else if( !strcmp( id, TW_TESTCLAP_DIRTYLOOP_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_dirtyloop; }
   else if( !strcmp( id, TW_TESTCLAP_RESCANLEVEL_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_rescanlevel; }
   else if( !strcmp( id, TW_TESTCLAP_RESCANLOOP_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_rescanloop; }
   else if( !strcmp( id, TW_TESTCLAP_RESCANRESET_ID ) )
                                                 { kind = TW_KIND_GAIN; desc = &s_desc_rescanreset; }
   else                                          { return NULL; }

   tw_testclap_t *self = (tw_testclap_t *)calloc( 1, sizeof( tw_testclap_t ) );
   if( !self )
      return NULL;

   self->host       = host;
   self->kind       = kind;
   self->gain       = 1.0;
   self->report     = 0.0;
   self->clip       = 0.0;
   self->skew       = 0.0;
   self->maxFrames  = 0;
   self->sampleRate = 48000.0;
   self->active     = 0;
   self->restartsOnReset = !strcmp( id, TW_TESTCLAP_RESTART_ID );
   self->zeroOnReattach = !strcmp( id, TW_TESTCLAP_REOPEN_ID );
   self->marksDirtyEveryFlush = !strcmp( id, TW_TESTCLAP_DIRTYLOOP_ID );
   self->marksDirtyOnShow = !strcmp( id, TW_TESTCLAP_DIRTY_ID ) || self->marksDirtyEveryFlush;
   self->revertsOnHide = !strcmp( id, TW_TESTCLAP_STATETOGGLE_ID );
   self->flushOnlyIdle = !strcmp( id, TW_TESTCLAP_GUIPROC_ID );
   self->stateLevelOnShow = !strcmp( id, TW_TESTCLAP_STATELEVEL_ID ) || self->revertsOnHide;
   self->stateLevel = 1.0;
   self->rescanLevelOnShow = !strcmp( id, TW_TESTCLAP_RESCANLEVEL_ID );
   self->rescanEveryFlush  = !strcmp( id, TW_TESTCLAP_RESCANLOOP_ID );
   self->rescanOnHostCall  = !strcmp( id, TW_TESTCLAP_RESCANRESET_ID );
   self->hasGui     = !strcmp( id, TW_TESTCLAP_GUI_ID ) || self->restartsOnReset ||
                      self->zeroOnReattach || self->marksDirtyOnShow || self->flushOnlyIdle ||
                      self->stateLevelOnShow || self->rescanLevelOnShow ||
                      self->rescanEveryFlush || self->rescanOnHostCall;
   self->guiScale   = 1.0;
   self->monoPorts  = !strcmp( id, TW_TESTCLAP_MONOSPLIT_ID ) ||
                      !strcmp( id, TW_TESTCLAP_MONOGAIN_ID );
   self->widenPorts = !strcmp( id, TW_TESTCLAP_WIDEN_ID );
   self->midiDialect = !strcmp( id, TW_TESTCLAP_SINE_MIDI_ID );
   self->tailMain   = !strcmp( id, TW_TESTCLAP_SPLITTAIL_ID );
   self->duckThreshold = 0.01;
   self->duckGain      = 0.25;
   self->duckSince     = TW_DUCK_HOLD + 1u;

   /* QBX-369 / QBX-400: tw.test.clap.gain only, and only when asked. */
   if( !strcmp( id, TW_TESTCLAP_ID ) ) {
      const char *lat = getenv( "TW_TESTCLAP_LATENCY" );
      const long  n   = lat ? strtol( lat, NULL, 10 ) : 0;
      if( n > 0 && n < 1000000 ) {
         self->latency   = (uint32_t)n;
         self->latBuf[0] = (float *)calloc( (size_t)n, sizeof( float ) );
         self->latBuf[1] = (float *)calloc( (size_t)n, sizeof( float ) );
         if( !self->latBuf[0] || !self->latBuf[1] ) {
            free( self->latBuf[0] ); free( self->latBuf[1] ); free( self );
            return NULL;
         }
      }
   }

   /* proposal 60 M1: the latency fixture's ring, allocated once here so a
    * Latency change in process() never allocates. */
   if( kind == TW_KIND_LATENCY ) {
      self->latency = TW_LAT_DEFAULT;
      self->ring[0] = (float *)calloc( (size_t)TW_LAT_RING, sizeof( float ) );
      self->ring[1] = (float *)calloc( (size_t)TW_LAT_RING, sizeof( float ) );
      if( !self->ring[0] || !self->ring[1] ) {
         free( self->ring[0] ); free( self->ring[1] ); free( self );
         return NULL;
      }
   }

   self->base.desc            = desc;
   self->base.plugin_data     = self;
   self->base.init            = tc_init;
   self->base.destroy         = tc_destroy;
   self->base.activate        = tc_activate;
   self->base.deactivate      = tc_deactivate;
   self->base.start_processing = tc_start_processing;
   self->base.stop_processing  = tc_stop_processing;
   self->base.reset            = tc_reset;
   self->base.process          = tc_process;
   self->base.get_extension    = tc_get_extension;
   self->base.on_main_thread   = tc_on_main_thread;

   return &self->base;
}

static const clap_plugin_factory_t s_factory = {
   .get_plugin_count      = tc_factory_count,
   .get_plugin_descriptor = tc_factory_descriptor,
   .create_plugin         = tc_factory_create,
};

/* ----------------------------------------------------------------- entry */

static bool tc_entry_init( const char *path )
{
   (void)path;
   return true;
}

static void tc_entry_deinit( void )
{
}

static const void *tc_entry_get_factory( const char *id )
{
   if( id && !strcmp( id, CLAP_PLUGIN_FACTORY_ID ) )
      return &s_factory;
   return NULL;
}

CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
   .clap_version = CLAP_VERSION_INIT,
   .init         = tc_entry_init,
   .deinit       = tc_entry_deinit,
   .get_factory  = tc_entry_get_factory,
};

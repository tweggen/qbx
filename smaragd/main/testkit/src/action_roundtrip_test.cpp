#include "app/actions/saction.h"
#include "app/actions/sactionregistry.h"
#include "app/testkit/sactionscript.h"
#include <QDomDocument>
#include <QString>
#include <QStringList>
#include <cmath>
#include <iostream>

// Audit every registered action for XML round-trip correctness:
//   create → readXml(fixture) → writeXml → readXml → writeXml, verify identical.
//
// Two things changed in proposal 08 M5, because this binary was built but never
// registered with CTest — so it had never gated anything, and it was RED:
//
//  1. FIXTURES. A default-constructed action is not necessarily a VALID one:
//     assert-audio-energy, assert-audio-peak, assert-file-contains and
//     assert-sidecar all (correctly) reject their own default XML, because a
//     filename / path / aspect is mandatory. Testing the default instance
//     therefore tested nothing for them and reported four failures. A verb with
//     a fixture below is loaded from it first, so the round trip runs over
//     REPRESENTATIVE field values instead of zeroes.
//  2. Fixture attributes must SURVIVE. write→read→write cannot catch a field
//     that readXml never reads (it is absent from both sides and compares
//     equal) — which is exactly the shape of the bug M5 fixed in
//     remove-plugin's inverse. So every attribute a fixture declares is also
//     checked against what writeXml produced.

namespace {

struct Fixture {
    const char *verb;
    const char *xml;
};

// One representative element per verb that needs non-default values. Optional
// attributes that are only written when non-default (an `absent='false'` say)
// must NOT appear here — they would legitimately not come back.
const Fixture kFixtures[] = {
    // --- the comp-map verbs (proposal 43 N1). Four spellings of one action
    // type whose op is re-derived from the TAG in readXml, so each needs its
    // own fixture or the round trip would only ever exercise SetSegment.
    { "set-comp-segment",
      "<set-comp-segment clip='0,0' at='48000' take='1' xfade='2400'/>" },
    { "remove-comp-segment",
      "<remove-comp-segment clip='0,0' at='48000'/>" },
    { "move-comp-boundary",
      "<move-comp-boundary clip='0,0' at='48000' to='36000'/>" },
    { "set-comp-xfade",
      "<set-comp-xfade clip='0,0' at='48000' xfade='2400'/>" },
    // `whole` (QBX-186) is written only when SET, so the DEFAULT instance this
    // file audits without a fixture compares equal on an attribute neither
    // side writes — the vacuous shape point 2 of the header is about. The
    // fixture sets it, and so gates that `writeXml` emits it and `readXml`
    // reads it back: a flag lost in serialization would mean the undo stack
    // replayed an isolate as an extent-aware click.
    { "select-take",
      "<select-take clip='0,1' take='2' broadcast='0' whole='1'/>" },
    // --- QBX-245: THE ROOT QUALIFIER HAS TO SURVIVE THE WRITE. Each of
    // these three verbs read a qualified path and then wrote it back BARE,
    // so a replay of the undo stack, or a re-serialized script, addressed
    // the master. The fixtures carry a `Drums:` qualifier precisely because
    // point 2 of this file's header is what catches that: every attribute a
    // fixture declares is compared against what writeXml produced.
    { "set-selection", "<set-selection paths='Drums:0,0'/>" },
    // QBX-328: toggle-selection wrote its paths bare too.
    { "toggle-selection", "<toggle-selection paths='Drums:0,0'/>" },
    // QBX-334: and so did add-to-selection and remove-from-selection.
    { "add-to-selection", "<add-to-selection paths='Drums:0,0'/>" },
    { "remove-from-selection", "<remove-from-selection paths='Drums:0,0'/>" },
    { "set-feel-flow-mode",
      "<set-feel-flow-mode trackPath='Drums:0' mode='trained'/>" },
    { "learn-feel-flow", "<learn-feel-flow trackPath='Drums:0'/>" },
    // --- the user vault (plan 59 V0, QBX-356). assert-vault and
    // assert-vault-options refuse an element with nothing to check, and
    // vault-options-press one with no known button; the rest carry their
    // attributes so the write is compared against them.
    { "assert-vault",
      "<assert-vault state='present' source='env' root='env-vault' idWrites='0'"
      " formatWrites='0' created='0' proposalName='Smaragd Vault'"
      " contains='|format=1|'/>" },
    { "assert-vault-options",
      "<assert-vault-options contains='|choose=1|' absent='state=present'/>" },
    { "vault-options-press", "<vault-options-press button='forget'/>" },
    { "request-vault",       "<request-vault expect='0'/>" },
    { "set-vault-path",      "<set-vault-path path='vault'/>" },
    // --- the vault index (plan 59 V1, QBX-357). assert-vault-index refuses
    // an element that checks nothing, tag-vault-item one without a path, and
    // test-file-op one without a path or an op's own operand.
    { "rescan-vault",        "<rescan-vault wait='0' timeoutMs='5000' holdHashing='1'/>" },
    { "assert-vault-index",
      "<assert-vault-index path='Drums/kick.wav' sameAs='Dup/kick.wav'"
      " tags='dusty,kick' rehashes='5' conflicts='3' idle='1' timeoutMs='100'"
      " contains='|active=1|'/>" },
    { "tag-vault-item",
      "<tag-vault-item path='Drums/kick.wav' tags='kick,dusty' note='old'/>" },
    { "test-file-op",
      "<test-file-op op='rename' path='vault/a.wav' to='vault/b.wav'/>" },
    // --- roaming preferences (plan 59 V6, QBX-358). Each refuses an element
    // with nothing to check (or, for the deliver, nothing to copy).
    { "assert-option",
      "<assert-option key='mixer/soloScope' value='global' source='vault'/>" },
    { "assert-roaming-prefs",
      "<assert-roaming-prefs bound='1' groupWrites='0' conflictReports='0'"
      " root='vault' contains='|files='/>" },
    { "vault-sync-deliver",
      "<vault-sync-deliver from='deliver/look-and-feel.json'"
      " to='.prefs/look-and-feel.json'/>" },
    // --- vault references (plan 59 V2, QBX-359). place-vault-item takes the
    // item by hash or by its vault path, as a clip or onto a sampler layer;
    // find-missing needs a folder; the two asserts refuse an element that
    // checks nothing.
    { "place-vault-item",
      "<place-vault-item hash='sha256:4e839bfa329bb8610c6977e99a00fac8d4cd7106b4c68722431072509180134a'"
      " trackPath='0,1' timePos='96000' copy='1'/>" },
    { "find-missing",        "<find-missing folders='elsewhere;more' into='Found'/>" },
    { "assert-vault-refs",
      "<assert-vault-refs missing='2' vaultWaves='1' placeholders='1' contains='@clip'"
      " absent=':Drums/kick.wav:0|'/>" },
    { "assert-file-matches",
      "<assert-file-matches actual='a.qxp' expected='b.qxp' pattern='&lt;vaultref [^>]*/>'"
      " count='2'/>" },
    // --- the vault's trash (plan 59 V7, QBX-363). trash-vault-item and the
    // delete gesture need a path, restore-vault-item exactly one of entry and
    // path, the two asserts something to check, the tree verbs a dir and a
    // name.
    { "trash-vault-item",    "<trash-vault-item path='Drums/kick.wav'/>" },
    { "restore-vault-item",  "<restore-vault-item entry='2026-12-05-2/Drums/kick.wav'/>" },
    { "vault-trash-gesture",
      "<vault-trash-gesture op='delete' path='Drums/kick.wav' answer='yes' expect='done'/>" },
    { "assert-vault-trash",
      "<assert-vault-trash entries='1' moves='2' restores='1' emptied='0' refusals='1'"
      " gesture='trashed' contains='+sidecar' absent='open=1'/>" },
    { "set-recent-projects", "<set-recent-projects paths='a.qxp;b.qxp'/>" },
    { "capture-file-tree",   "<capture-file-tree dir='vault' name='before'/>" },
    { "assert-file-tree",
      "<assert-file-tree dir='vault' equalsCaptured='before' except='.trash/;Drums/kick.wav'/>" },
    // --- verbs whose readXml validates required attributes -------------------
    // Proposal 56 Q0: refuses a missing filePath or a non-positive layer.
    { "sampler-test-install",
      "<sampler-test-install trackPath='0' slotIndex='0' filePath='../test_stereo.wav'"
      " layer='1' rootKey='60' mode='oneshot' generation='1'/>" },
    // Proposal 56 Q1: the NassauDigital program verbs. The ones that carry
    // CHILDREN (add-zone's <layer>s, restore-sampler-values' <prior>s, the
    // reinsert verbs' CDATA) are where a lossy writer would hide: the
    // write->read->write string comparison below covers the children, the
    // attribute check covers the rest.
    { "add-zone",
      "<add-zone trackPath='0' slotIndex='0' keyLo='36' keyHi='47' mode='oneshot'>"
      "<layer src='test:a' velHi='90'/><layer src='test:b' velLo='91'/></add-zone>" },
    { "remove-zone",   "<remove-zone trackPath='0' slotIndex='1' zone='17'/>" },
    { "reinsert-zone",
      "<reinsert-zone trackPath='0' slotIndex='0' zone='17' at='2'>"
      "<![CDATA[<zone id=\"17\" keyLo=\"36\" zeta=\"z\" alpha=\"a\"/>]]></reinsert-zone>" },
    { "add-layer",     "<add-layer trackPath='0' slotIndex='0' zone='17' src='test:b' tune='2'/>" },
    { "remove-layer",  "<remove-layer trackPath='0' slotIndex='0' layer='18'/>" },
    { "reinsert-layer",
      "<reinsert-layer trackPath='0' slotIndex='0' layer='18' zone='17' at='1'>"
      "<![CDATA[<layer id=\"18\" src=\"x\"/>]]></reinsert-layer>" },
    { "set-zone",      "<set-zone trackPath='0' slotIndex='0' zone='all' tune='+2' pan='=-0.5'/>" },
    { "set-layer",     "<set-layer trackPath='0' slotIndex='0' layers='18;19' src='file:a.wav'/>" },
    { "set-sampler-program",
      "<set-sampler-program trackPath='0' slotIndex='0' name='Kit' polyphony='64'/>" },
    { "restore-sampler-values",
      "<restore-sampler-values trackPath='0' slotIndex='0' scope='zone'>"
      "<prior id='17' attr='tune' value='-93'/><prior id='18' attr='tune' value='2'/>"
      "</restore-sampler-values>" },
    { "select-zones",  "<select-zones trackPath='0' slotIndex='0' zones='3;7;12' mode='toggle'/>" },
    { "assert-sampler-program",
      "<assert-sampler-program trackPath='0' slotIndex='0' zones='2' nextId='6'"
      " equalsCaptured='a' ignoreNextId='1' installed='1'/>" },
    // Proposal 56 Q2: the generation test verbs.
    { "set-sampler-render-gate",
      "<set-sampler-render-gate trackPath='0' slotIndex='0' layer='2' ready='false'"
      " holdMs='400' settleBoundMs='500'/>" },
    { "assert-sampler-layer",
      "<assert-sampler-layer trackPath='0' slotIndex='0' layer='2' generation='2'"
      " rendering='0' pending='0' installs='2' src='file:../test_stereo.wav'"
      " captureTrackEpoch='e1' trackEpochAdvancedSince='e0' renders='3' asset='Src asset'/>" },
    { "wait-sampler-generations",
      "<wait-sampler-generations trackPath='0' slotIndex='0' timeoutMs='5000'/>" },
    // Proposal 56 Q6 (QBX-272): recording into the instrument, and the state
    // the landing reads.
    { "set-sampler-view",
      "<set-sampler-view trackPath='0' slotIndex='0' view='pad' padBank='1' pad='5'/>" },
    { "set-sampler-record-input",
      "<set-sampler-record-input trackPath='0' slotIndex='0' input='audio:dev:3'/>" },
    // QBX-277: a pad's key, in the program's <Pads> table.
    { "set-pad-key",
      "<set-pad-key trackPath='Drums:0' slotIndex='1' n='20' key='45'/>" },
    // QBX-278: a library program on the instance.
    { "set-sampler-library",
      "<set-sampler-library trackPath='Drums:0' slotIndex='1' path='lib/kit.ndp'/>" },
    { "rebase-sampler-library",
      "<rebase-sampler-library trackPath='Drums:0' slotIndex='1'/>" },
    { "hide-pad",
      "<hide-pad trackPath='Drums:0' slotIndex='1' n='93'/>" },
    // QBX-393: the sounds on two keys exchanged (or one moved).
    { "exchange-zone-keys",
      "<exchange-zone-keys trackPath='Drums:0' slotIndex='1' fromKey='39' toKey='38'/>" },
    { "flatten-sampler-library",
      "<flatten-sampler-library trackPath='Drums:0' slotIndex='1'/>" },
    { "restore-sampler-state",
      "<restore-sampler-state trackPath='Drums:0' slotIndex='1' library='1'"
      " base='&lt;NassauDigitalProgram version=&quot;1&quot;/&gt;'"
      " overlay='&lt;NassauDigitalOverlay version=&quot;1&quot;/&gt;'/>" },
    // QBX-351: a drum kit from a folder, its report seam and its fixture writer.
    { "map-drum-folder",
      "<map-drum-folder trackPath='Drums:0' slotIndex='1' path='kits/My Kit' maxSeconds='4.5'/>" },
    { "assert-drum-map",
      "<assert-drum-map trackPath='0' slotIndex='1' line='key=36|role=kick' contains='kick'"
      " absent='snare' lines='4' mapped='2' zones='2' unclassified='1' ambiguous='0'"
      " notOneShot='1' noFreeKey='0' skipped='3' byAudio='2' splitBySound='1'/>" },
    { "write-test-sample",
      "<write-test-sample path='kit/My Kit/BD 01.wav' kind='kick' ms='250' hz='55' seed='7'"
      " clear='kit'/>" },
    // QBX-279: the editor's seams. Every attribute non-default, so an unread
    // one cannot hide behind the default it is compared against.
    { "sampler-editor",
      "<sampler-editor trackPath='Drums:0' slotIndex='1' action='drop' view='map' bank='2'"
      " pad='7' key='60' vel='90' knob='zone.cutoff' values='1000;2000' press='0'"
      " text='&lt;set-zone/&gt;' cursor='4' choice='set-zone' payload='file:a.wav'"
      " target='key:60' focus='xml' item='New zone' expect='0'/>" },
    { "assert-sampler-editor",
      "<assert-sampler-editor trackPath='Drums:0' slotIndex='1' open='1' flag='0'"
      " contains='|view=pad|' absent='|tap=1|'/>" },
    { "sampler-hold-keys",
      "<sampler-hold-keys trackPath='Drums:0' slotIndex='1' keys='40;52' release='40'"
      " velocity='90' channel='3'/>" },
    { "place-sampler-recording",
      "<place-sampler-recording trackPath='Drums:0' slotIndex='1' filePath='take.wav'"
      " srcOffset='480' length='96000' target='key' key='67'/>" },
    { "create-file-asset",
      "<create-file-asset filePath='take.wav' srcOffset='480' length='96000'"
      " assetName='Recording 2'/>" },
    { "assert-sampler-recording-level",
      "<assert-sampler-recording-level trackPath='0' slotIndex='0' layer='2' filename='r.wav'"
      " noteFrame='1000' offset='0' frameCount='20000' tolerance='0.02'/>" },
    { "assert-audio-energy",
      "<assert-audio-energy filename='r.wav' minRms='0.09' maxRms='0.11'"
      " startFrame='48000' frameCount='96000' channel='1'/>" },
    // QBX-529
    { "assert-audio-holes",
      "<assert-audio-holes filename='r.wav' channel='1' startFrame='1024' frameCount='96000'"
      " threshold='0.001' minFrames='128' maxFrames='2048' minHoles='1' maxHoles='2'/>" },
    { "set-input-late-block",
      "<set-input-late-block block='5' ms='25.5'/>" },
    { "assert-audio-peak",
      "<assert-audio-peak filename='r.wav' maxPeak='0.5' startFrame='1024'"
      " frameCount='2048' channel='0'/>" },
    { "assert-audio-length",
      "<assert-audio-length filename='r.wav' minFrames='190000'"
      " maxFrames='200000'/>" },
    // No startFrame: these writers omit their default-valued optional
    // attributes, and a fixture must only declare what comes back.
    { "assert-audio-frequency",
      "<assert-audio-frequency filename='r.wav' minHz='430' maxHz='450'"
      " frameCount='48000' channel='0'/>" },
    // minDiffRms is written only when >= 0 (the default -1 means "not checked"),
    // so the fixture gives it a real value to keep it in the audit.
    { "assert-channels-differ",
      "<assert-channels-differ filename='r.wav' channelA='0' channelB='3'"
      " minRmsDelta='0.250000' minDiffRms='0.100000' startFrame='4000'"
      " frameCount='4000'/>" },
    // Same shape (minDiffRms only written when >= 0), plus a clip path, which a
    // default instance does not have. maxDemands, contendCacheMs and
    // staleAfterDemand are also written only when non-default (QBX-223 added
    // all three), so the fixture spells each one out or they are not audited.
    { "assert-clip-channels",
      "<assert-clip-channels clip='0,0' position='4096' expectChannels='2'"
      " channelA='0' channelB='1' minRmsDelta='0.150000'"
      " minDiffRms='0.150000' maxDemands='2' contendCacheMs='120'"
      " staleAfterDemand='true'/>" },
    // Proposal 36 B4. minDiffRms/minRms are only written when >= 0, and the
    // driver is always written (its default is meaningful: "scheduler" and
    // "pull" exercise two different halves of the engine).
    { "assert-track-channels",
      "<assert-track-channels trackPath='0' position='65536' expectChannels='2'"
      " channelA='0' channelB='1' minRmsDelta='0.150000'"
      " minDiffRms='0.150000' minRms='0.100000' driver='pull'/>" },
    { "assert-master-sums",
      "<assert-master-sums position='65536' tolerance='0.001' stride='97'"
      " minRms='0.010000'/>" },
    // expectSilence is only written when true, so it stays out of the fixture.
    { "assert-source-position",
      "<assert-source-position filename='r.wav' startFrame='40960'"
      " frameCount='4096' channel='0' expectSourceFrame='40960'"
      " tolerance='2048' expectSourceFrameAny='0,40960' minConfidence='5.000'/>" },
    { "assert-file-contains",
      "<assert-file-contains path='p.qxp' text='uid=&apos;x&apos;'"
      " absent='true'/>" },
    // maxReportedDiffs is written only when it is NOT the default 8, so the
    // fixture gives it another value to keep it in the audit.
    { "assert-file-identical",
      "<assert-file-identical actual='r.wav' expected='../ref.wav'"
      " maxReportedDiffs='3' startFrame='48000' frameCount='96000'/>" },
    // Same shape: maxPages/maxBytes are written only when >= 0.
    { "report-page-memory",
      "<report-page-memory label='after render' maxPages='4096'"
      " maxBytes='1073741824'/>" },
    // durationSec is written only when > 0, so a fixture must give it one — it
    // is the only optional attribute `render` has.
    { "render",
      "<render filename='r.wav' format='wav' quality='10'"
      " durationSec='2.5'/>" },
    // QBX-187's seam: its CHILDREN are the payload, written back by
    // SCompositeAction::writeXml and read again through the registry.
    { "apply-composite",
      "<apply-composite><set-property key='k' value='[1]' undoable='1'/>"
      "<set-property key='j' value='[2]'/></apply-composite>" },
    // QBX-344's probe: both flags are written only when set, and the assert
    // refuses an element that checks nothing, so each needs a fixture.
    { "probe-lifetime",
      "<probe-lifetime fail='1' failInverse='1'/>" },
    { "assert-lifetime-probe",
      "<assert-lifetime-probe made='4' live='2'/>" },
    // level is written only when non-empty; minCount/maxCount always are.
    { "assert-log",
      "<assert-log contains='SFutureThing' minCount='2' maxCount='4'"
      " level='warn'/>" },
    // minFrames, leadSilenceFrames and stripLeadZeroBlocks are only written
    // when set, so a fixture must give all three one (QBX-222 added the second,
    // QBX-168 the third).
    { "dump-playback-capture",
      "<dump-playback-capture filename='playback.wav' minFrames='315392'"
      " leadSilenceFrames='1024' stripLeadZeroBlocks='1'/>" },
    { "assert-sidecar",
      "<assert-sidecar aspect='onsets' minRecords='1' maxRecords='4'"
      " expectExists='true'/>" },
    // All three slip attributes at once: each is written only when present,
    // so a fixture naming just one would leave the other two untested.
    { "slip-clip",
      "<slip-clip clip='0,1' startOffset='48000' srcStart='24000'"
      " loopStart='12000'/>" },

    // --- the five plugin verbs (proposal 08) --------------------------------
    // insert-plugin/remove-plugin carry the opaque plugin STATE chunk since M5:
    // the base64 below is the 'TWCP' frame the CLAP backend writes.
    { "insert-plugin",
      "<insert-plugin trackPath='0' slotIndex='1' format='clap'"
      " uid='tw.test.clap.stereoskew' name='Skew' vendor='Smaragd'"
      " path='twtestclap.clap' nIn='2' nOut='2'"
      " state='VFdDUAEAAAAAAAAAAAAAQAAAAAAAAAAA'/>" },
    // The INSTRUMENT flag (proposal 37 P3b) is written only when true, so it
    // needs a fixture of its own: the effect row above cannot cover an
    // attribute it correctly never emits.
    { "insert-plugin",
      "<insert-plugin trackPath='0' slotIndex='0' format='clap'"
      " uid='tw.test.clap.sine' name='Sine' vendor='Smaragd'"
      " path='twtestclap.clap' nIn='0' nOut='2' isInstrument='true'/>" },
    { "remove-plugin",
      "<remove-plugin trackPath='0' slotIndex='1' format='clap'"
      " uid='tw.test.clap.stereoskew' name='Skew' vendor='Smaragd'"
      " path='twtestclap.clap' nIn='2' nOut='2'"
      " state='VFdDUAEAAAAAAAAAAAAAQAAAAAAAAAAA'/>" },
    { "set-plugin-bypass",
      "<set-plugin-bypass trackPath='0' slotIndex='2' bypassed='true'/>" },
    { "reorder-plugin",
      "<reorder-plugin trackPath='0' fromIndex='2' toIndex='0'/>" },
    { "set-plugin-param",
      "<set-plugin-param trackPath='0' slotIndex='1' paramId='7'"
      " value='2.5'/>" },

    // --- the clip verbs that became path-addressed --------------------------
    // add-sample/remove-sample used to carry a top-level `trackIndex`, which is
    // why a clip on a NESTED (grouped) track could not be named at all. The
    // fixtures use a two-level path deliberately: a one-element path would
    // round-trip even through the old int field.
    { "add-sample",
      "<add-sample trackPath='0,1' filePath='x.wav' timePos='96000'"
      // Plan 59 V2: a vault placement's reference rides along.
      " vaultHash='sha256:4e839bfa329bb8610c6977e99a00fac8d4cd7106b4c68722431072509180134a'"
      " vaultSize='28844' vaultName='kick.wav' vaultHint='Drums/kick.wav' vaultId='v1'/>" },
    { "remove-sample",
      "<remove-sample trackPath='0,1' clipIndex='1' filePath='x.wav'"
      " timePos='96000'/>" },

    // --- the lane flag verbs ------------------------------------------------
    // Two-level paths deliberately: a top-level-only `trackIndex` (which is
    // what solo/mute effectively had before there was any verb at all) would
    // round-trip a one-element path just fine and prove nothing.
    { "set-track-solo",  "<set-track-solo trackPath='1,0' solo='1'/>" },
    { "set-track-mute",  "<set-track-mute trackPath='1,1' muted='1'/>" },
    { "set-track-volume",
      "<set-track-volume trackPath='1,0' volume='-6'/>" },
    { "set-track-pan",
      "<set-track-pan trackPath='1,0' pan='-0.5'/>" },
    { "assert-track-pan",
      "<assert-track-pan trackPath='1,0' pan='-0.5' tolerance='1e-6'/>" },
    // A non-empty name, deliberately: the default is the empty string, which an
    // unread attribute also produces.
    { "set-track-name",
      "<set-track-name trackPath='1,1' name='Drum bus'/>" },

    // Proposal 45 AC4.2. `$master` is the SPATH_MASTER sentinel, which is the
    // only spelling that reaches a lane outside childLinks() -- so the round
    // trip is also what proves qualifiedToString() puts it back verbatim.
    // `clear` is the INVERSE-only form and is deliberately absent here: a
    // hand-written element must round-trip without it.
    { "set-lane-hidden",
      "<set-lane-hidden trackPath='$master' hidden='0'/>" },

    // A NON-default width, deliberately: the default (2) is what an unread
    // attribute also produces, so a fixture of 2 would round-trip through a
    // readXml that ignored the attribute entirely.
    { "set-project-channels",
      "<set-project-channels channels='6'/>" },

    // --- the M5 plugin-UI verbs --------------------------------------------
    { "assert-plugin-strip",
      "<assert-plugin-strip trackIndex='0' slotCount='2' slotIndex='1'"
      " contains='state=Missing' absent='reload=0' strayWindows='0'/>" },
    { "plugin-editor-set-param",
      "<plugin-editor-set-param trackIndex='0' slotIndex='0' paramId='1'"
      " value='0.25' gesture='double-click'/>" },

    // --- the P3b instrument verb -------------------------------------------
    { "assert-instrument-slot",
      "<assert-instrument-slot trackPath='0,1' trackIndex='0' present='1'"
      " uid='tw.native.303' format='tw' mode='MonoSpread' state='Active'"
      " minTailFrames='24000' maxTailFrames='24000' hasFeed='1'/>" },

    // --- the multi-track selection verbs ------------------------------------
    // Two-level paths and a modifier COMBINATION deliberately: the modifier
    // string is re-derived from parsed flags on write, so a single-modifier
    // fixture would not catch a dropped one.
    { "select-track",
      "<select-track trackPath='1,0' modifiers='ctrl+shift'/>" },
    { "track-head-toggle",
      "<track-head-toggle trackPath='1,0' control='solo' on='0'/>" },
    { "click-monitor-speaker",
      "<click-monitor-speaker trackPath='1,0' button='right' item='Auto (tape machine)'/>" },
    { "pick-arm-menu",
      "<pick-arm-menu trackPath='1,0' item='Input device &gt; None'/>" },
    { "assert-monitor-menu",
      "<assert-monitor-menu trackPath='1,0' menu='arm' contains='On=0' absent='Loud'"
      " sameAs='speaker'/>" },
    { "drag-track",
      "<drag-track trackPath='1,0' targetRow='2' mode='before'/>" },
    { "assert-track-selection",
      "<assert-track-selection paths='0;1,0' primary='1,0'/>" },
    // assert-selection writes root/count only when the fixture set them
    // (QBX-230), so the fixture carries BOTH -- an absent-on-both-sides
    // attribute is compared by neither side and would gate nothing.
    { "assert-selection",
      "<assert-selection paths='Drums:0,0;Drums:0,1' root='Drums' count='2'/>" },
    { "click-lane",
      "<click-lane trackPath='1,0' time='48000' modifiers='ctrl+shift'/>" },

    // --- the event-clip verbs (proposal 37 P1) ------------------------------
    // Two-level paths throughout, for the reason above. `duration` here is in
    // TICKS (the clip's own unit); everything else positional is frames.
    { "insert-midi-clip",
      "<insert-midi-clip trackPath='1,0' timePos='96000' duration='3840'"
      " name='Verse'/>" },
    { "import-midi-file",
      "<import-midi-file trackPath='1,0' filePath='../song.mid'"
      " timePos='96000' mode='merged' newTracks='0'/>" },
    // Both addressing attributes at once: each is written only when present,
    // so a fixture naming one would leave the other untested.
    { "export-midi-file",
      "<export-midi-file filePath='out.mid' clip='1,0' trackPath='1'"
      " type='0'/>" },
    { "add-note",
      "<add-note clip='1,0' tick='960' dur='480' key='64' velocity='90'"
      " channel='2' releaseVelocity='32' take='1' broadcast='0'/>" },
    { "remove-note",
      "<remove-note clip='1,0' tick='960' key='64' channel='2' take='1'"
      " broadcast='0'/>" },
    // The batch verbs carry CHILD elements, so the round trip has to survive
    // the children as well as the attributes.
    { "set-notes",
      "<set-notes clip='1,0' take='1' broadcast='0'>"
      "<n tick='0' dur='480' key='60' velocity='100' channel='0'/>"
      "<n tick='960' dur='240' key='67' velocity='80' channel='0'/>"
      "</set-notes>" },
    { "set-events",
      "<set-events clip='1,0' take='1'>"
      "<e k='cc' t='480' ch='0' p='7' v='64'/>"
      "<e k='note' t='0' d='480' ch='0' key='60' v='100'/>"
      "</set-events>" },
    { "add-event",
      "<add-event clip='1,0' kind='cc' tick='480' channel='2' key='64' p='7'"
      " v='64' v2='2' text='hello' blob='07a120' take='1'/>" },
    { "remove-event",
      "<remove-event clip='1,0' kind='cc' tick='480' channel='2' p='7'"
      " take='1'/>" },
    { "quantize-notes",
      "<quantize-notes clip='1,0' grid='1/8t' strength='0.75' swing='0.15'"
      " take='1' broadcast='0'/>" },
    { "set-midi-cut",
      "<set-midi-cut clip='1,0' transpose='-12' velocityScale='0.5'"
      " channel='3' take='1' broadcast='0'/>" },
    // --- automation (proposal 37 P5) ------------------------------------
    // `owner` is an index path; the TARGET's space decides whether it names a
    // lane, a slot's track, or a placement — so every row below carries a
    // target and, where it is a slot, a slotIndex.
    { "add-automation-lane",
      "<add-automation-lane owner='0' target='self:Volume' mode='read'>"
      "<p t='0' v='-60' c='linear'/>"
      "<p t='192000' v='0' c='linear'/>"
      "</add-automation-lane>" },
    { "remove-automation-lane",
      "<remove-automation-lane owner='0,1' target='cut:Gain' take='1'/>" },
    { "set-automation-mode",
      "<set-automation-mode owner='0' target='param:7' slotIndex='2'"
      " mode='latch'/>" },
    { "add-automation-point",
      "<add-automation-point owner='0' target='self:Volume' time='96000'"
      " value='-30' curve='exp' tension='2.5'/>" },
    { "remove-automation-point",
      "<remove-automation-point owner='0' target='self:Muted' time='48000'"
      " value='1'/>" },
    { "move-automation-point",
      "<move-automation-point owner='0' target='param:0' slotIndex='1'"
      " time='96000' value='2' toTime='120000' toValue='1.5'/>" },
    { "set-automation-points",
      "<set-automation-points owner='0,1' target='cut:Gain' from='0'"
      " to='192000' take='1'>"
      "<p t='0' v='1' c='linear'/>"
      "<p t='192000' v='0' c='linear'/>"
      "</set-automation-points>" },
    { "assert-automation-value",
      "<assert-automation-value owner='0' target='self:Volume' time='96000'"
      " value='-30' tolerance='1e-9' mode='read' pointCount='2'/>" },
    { "set-tempo", "<set-tempo bpm='132.5'/>" },
    { "set-link-timebase",
      "<set-link-timebase clip='1,0' timebase='time'/>" },
    { "set-track-midi-routing",
      "<set-track-midi-routing trackPath='1,0' routing='parent'/>" },
    // set-track-midi-output is ABSOLUTE, so every attribute is always written
    // (an omitted channel would otherwise read back as "as authored" and undo
    // would restore the wrong thing).
    { "set-track-midi-output",
      "<set-track-midi-output trackPath='1,0' port='capture' channel='2'"
      " offsetMs='-200'/>" },

    // Proposal 21 L1b. All three are ABSOLUTE, so every attribute is always
    // written and every one of them must survive the round trip: an omitted
    // `armed` would read back as 0 and undo would un-arm a track the user
    // never touched.
    { "arm-track", "<arm-track trackPath='1,0' armed='1'/>" },
    { "set-track-input",
      "<set-track-input trackPath='1,0' input='audio:default:3'/>" },
    { "set-monitor-mode", "<set-monitor-mode trackPath='1,0' mode='on'/>" },

    // Audio recording (proposal 21 L3b). record-start / record-stop carry no
    // attributes at all, so they need no fixture row; assert-recorded-clip
    // writes only what is non-default, so only the attributes below may be
    // declared here.
    { "assert-recorded-clip",
      "<assert-recorded-clip trackPath='1,0' clips='1' takes='3' passes='3'"
      " startFrame='48000' startTolerance='0' durationFrames='48000'"
      " durationTolerance='0' minDurationFrames='24000' maxDurationFrames='96000'"
      " inputLatencyFrames='4800' outputLatencyFrames='1024'"
      " backingDelayFrames='10240'"
      " userOffsetFrames='-960' compensationFrames='-6784' trimmedFrames='0'"
      " growing='true' previewNonEmpty='true' sourceAtStartFrame='0'"
      " sourceTolerance='2048' inputDevice='qxa-record-input'/>" },
    // QBX-523: the relative form of the source claim, written only when set.
    { "assert-recorded-clip",
      "<assert-recorded-clip trackPath='0' clips='1' sourceMatchesMapping='true'"
      " sourceTolerance='512'/>" },
    { "place-recording",
      "<place-recording trackPath='0' filePath='x.wav' timePos='96000'"
      " srcOffset='48000' length='24000'/>" },

    // MIDI recording (proposal 21 L4). Both verbs carry CHILD elements, so the
    // round trip has to survive the events as well as the attributes; the
    // children are `<e .../>` and not `<n .../>` because a recorded pass
    // carries CCs as well as notes and the note spelling would read a CC back
    // as a NoteOn. record-start / record-stop still carry no attributes.
    { "add-midi-take",
      "<add-midi-take clip='1,0' index='2' activate='0' name='Take 3'"
      " lengthTicks='3840'>"
      "<e k='note' t='0' d='480' ch='0' key='60' v='100'/>"
      "<e k='note' t='960' d='240' ch='0' key='67' v='80'/>"
      "</add-midi-take>" },
    { "place-midi-recording",
      "<place-midi-recording trackPath='1,0' timePos='96000'"
      " durationTicks='3840' mode='overdub' quantize='1/16' name='Rec'>"
      "<e k='note' t='0' d='480' ch='0' key='60' v='100'/>"
      "<e k='cc' t='480' ch='0' p='7' v='64'/>"
      "</place-midi-recording>" },
    // An UN-ARMED edit-group member's call (QBX-191): no events at all, and
    // the three attributes the recorder's group block adds.
    { "place-midi-recording",
      "<place-midi-recording trackPath='1' timePos='48000'"
      " durationTicks='1920' mode='takes' quantize='off' name='MIDI Recording'"
      " armed='0' groupStart='0' groupLength='192000'/>" },
    { "assert-midi-recorded",
      "<assert-midi-recorded trackPath='1,0' clips='1' takes='3' minTakes='2'"
      " passes='3' minPasses='2' notes='8' minNotes='4' events='2'"
      " startFrame='48000' startTolerance='0' durationFrames='96000'"
      " durationTolerance='0' mode='new-take' quantize='1/16'"
      " contains='rec=off'/>" },

    // --- the event test verbs ----------------------------------------------
    // clip AND trackPath, kind, contains and velocityTolerance are each
    // written only when set, so the fixture sets every one of them.
    { "assert-midi-events",
      "<assert-midi-events scope='feed' clip='1,0' trackPath='1' take='1'"
      " kind='noteoff-synth' at='24000' tolerance='64' key='60'"
      " velocity='100' velocityTolerance='2' channel='0' count='2'"
      " minCount='1' maxCount='3' startFrame='48000' frameCount='96000'"
      " contains='dur=48000'/>" },
    { "assert-midi-file",
      "<assert-midi-file filename='out.mid' trackCount='3' noteCount='6'"
      " eventCount='10' firstTick='0' ppq='960' format='1'/>" },
    // --- the event-editor verbs (proposal 37 P4) ---------------------------
    // Every attribute is written unconditionally by these four, so a fixture
    // declaring all of them keeps all of them in the audit.
    // The PLAY mode of proposal 21 L2 is folded in rather than given a second
    // fixture: the lookup returns the FIRST match for a verb, so one element
    // has to carry every attribute. `release` is absent because writeXml omits
    // it when false, which is the rule the header above states.
    { "virtual-key",
      "<virtual-key key='67' velocity='90' durationTicks='480' hold='1'"
      " durationMs='250'/>" },
    // The live-instrument assertions (proposal 21 L2).
    { "assert-audio-onset",
      "<assert-audio-onset filename='cap.wav' channel='1' startFrame='4096'"
      " threshold='0.05' window='128' minFrame='0' maxFrame='12288'"
      " afterMidiIn='1'/>" },
    // ...scanning from the last injection (QBX-386).
    { "assert-audio-onset",
      "<assert-audio-onset filename='cap.wav' channel='0' startFrame='0'"
      " threshold='0.05' window='64' minFrame='0' maxFrame='12288'"
      " afterMidiIn='1' fromMidiIn='1'/>" },
    // ...and its two-channel form (QBX-271): exclusive with afterMidiIn.
    { "assert-audio-onset",
      "<assert-audio-onset filename='cap.wav' channel='0' startFrame='0'"
      " threshold='0.05' window='64' maxFrame='64' refChannel='1'/>" },
    { "assert-live-plan",
      "<assert-live-plan contains='[F live=' absent='frozen=B'/>" },
    { "assert-render-policy",
      "<assert-render-policy liveThreadRefusals='0' liveOwnedRefusals='64'"
      " minLiveOwnedRefusals='1' maxNodeRetries='0' maxMissPages='0'"
      " maxDepthDrops='0' minPlanDepth='12'/>" },
    // Transport polish (proposal 21 L5). Every optional attribute is present,
    // because each of them is written only when it was given.
    { "assert-metronome-clicks",
      "<assert-metronome-clicks filename='met.wav' channel='1'"
      " startFrame='4096' threshold='0.05' window='128' minGapFrames='4800'"
      " count='8' minCount='4' maxCount='12' accentEvery='4'"
      " intervalFrames='24000' toleranceFrames='1024'"
      " accentRatio='1.8' silenceMaxRms='0.01' firstFrame='2048'"
      " firstTolerance='512'/>" },
    { "set-count-in", "<set-count-in bars='2'/>" },
    { "set-pre-roll",  "<set-pre-roll bars='1'/>" },
    // edge='end' deliberately: with an empty edge and lane='notes', readXml
    // DEFAULTS toKey to key (a move needs a destination, a resize does not),
    // which would hide a dropped toKey.
    { "drag-note",
      "<drag-note clip='1,0' tick='960' key='64' channel='2' toTick='1920'"
      " toKey='67' edge='end' lane='notes' toValue='90' phase='press-move'/>" },
    // `repeat` is non-zero deliberately: 0 is the default, so a dropped
    // attribute would read back identical and hide itself.
    // Non-default values, so a dropped attribute cannot read back identical.
    { "assert-property",
      "<assert-property key='rangeStart' equals='725035'/>" },
    { "drag-range",
      "<drag-range from='192000' to='384000' phase='press-move'/>" },
    { "assert-transport-readout",
      "<assert-transport-readout contains='mode=bars' absent='mode=time'/>" },
    // QBX-364. Both attributes written only when given; `ms` always.
    { "assert-transport-row",
      "<assert-transport-row contains='latency_readout=1' absent='=0|'/>" },
    { "show-latency-reading", "<show-latency-reading ms='9999.9'/>" },
    { "assert-latency-report",
      "<assert-latency-report contains='in 920 fr' absent='in 1001 fr'/>" },
    { "assert-heard-position",
      "<assert-heard-position contains='heard=11264|' absent='drawnLag=0|'/>" },
    { "assert-playhead-edit",
      "<assert-playhead-edit contains='clipLag=11264|' owner='1' target='param:0'"
      " slotIndex='0' take='2' clip='1,1' noteClip='2,0' noteKey='62'/>" },
    { "assert-status-bar",
      "<assert-status-bar contains='soloRoots=Drums' absent='soloShown=0'/>" },
    { "click-solo-indicator", "<click-solo-indicator/>" },
    // QBX-142. assert-follow writes each attribute only when given and
    // refuses neither; advance-locator writes viewFraction INSTEAD of
    // position when it is given, so the fixture takes that branch.
    { "assert-follow",
      "<assert-follow contains='last=caught-up' absent='deferred=1'/>" },
    { "advance-locator", "<advance-locator viewFraction='0.9'/>" },
    // QBX-176. Every attribute is written only when given (`reason` by
    // PRESENCE: an empty one asserts "no reason given"), so the fixture gives
    // all five, `shown` at its non-default 0.
    { "assert-last-refusal",
      "<assert-last-refusal none='1' verb='arm-track' reason='x' shown='0'"
      " announced='1'/>" },
    { "event-editor-key",
      "<event-editor-key clip='1,0' key='right' repeat='3'/>" },
    // `tick` and `key` are non-default (0 and 60) for the same reason.
    { "event-editor-double-click",
      "<event-editor-double-click clip='1,0' tick='1920' key='64'/>" },
    // Non-default values throughout, for the reason the rows above give.
    { "scroll-event-editor-time",
      "<scroll-event-editor-time clip='1,0' to='end'/>" },
    { "drag-note-past-edge",
      "<drag-note-past-edge clip='1,0' tick='960' key='64' edge='top' steps='3'/>" },
    // Every attribute non-default (controller 1, tick 0, value 0), so a dropped
    // one cannot read back identical.
    { "draw-cc",
      "<draw-cc clip='1,0' controller='64' tick='960' value='127'/>" },
    // `steps` is non-default deliberately, for the reason the row above gives:
    // 4 is the default, so a dropped attribute would read back identical.
    { "fader-drag",
      "<fader-drag trackPath='0' db='-6' steps='7'/>" },
    // `clip` is non-default (-1) and `at` non-zero, for the reason the two
    // rows above give: a default value would read back identical.
    { "arranger-menu",
      "<arranger-menu trackPath='0' at='96000' clip='2' item='new-midi-clip'/>" },
    { "assert-arranger-menu",
      "<assert-arranger-menu trackPath='0' at='96000' clip='2'"
      " contains='new-midi-clip=1' absent='no-such-item'/>" },
    // QBX-209: `path` is the only attribute and is required, so there is no
    // default for a dropped one to read back as.
    { "queue-sample-file",
      "<queue-sample-file path='../test_sawtooth.wav'/>" },
    { "assert-event-editor",
      "<assert-event-editor clip='1,0' kind='pianoroll' contains='notes=2'"
      " absent='empty=1' grabPng='roll.png' grabWidth='640'"
      " grabHeight='320'/>" },
    // QBX-433 / QBX-432. Every attribute written only when given, so the
    // rows give all of them, each non-default.
    { "assert-piano-roll-playhead",
      "<assert-piano-roll-playhead clip='Drums:1,0' contains='bright=1|'"
      " absent='moves=0|' minFrame='48000' maxFrame='96000' minMoves='2'/>" },
    // QBX-434: durationMs is written only when set (tap).
    { "piano-roll-key",
      "<piano-roll-key clip='1,0' phase='tap' key='64' pointer='2'"
      " durationMs='250'/>" },
    { "assert-audition",
      "<assert-audition contains='held=1|' absent='hold=-|'/>" },
    { "assert-piano-roll-keys",
      "<assert-piano-roll-keys clip='1,0' contains='input=60|'"
      " absent='playback=-|'/>" },
    { "assert-track-head",
      "<assert-track-head trackPath='1,0' headHeight='132'"
      " contains='density=Full' absent='I=1' grabPng='head.png'"
      " grabWidth='160' grabHeight='160'/>" },
    { "assert-button-contrast",
      "<assert-button-contrast trackPath='1,0' headHeight='132'"
      " buttons='M,S,R' min='7' contains='M.rest:' absent='native'"
      " mixerTrack='Drums' arrangement='Riff' sameAsHead='1'/>" },

    // --- the mixer-pane verbs (proposal 48 M1) ------------------------------
    { "assert-mixer-pane",
      "<assert-mixer-pane track='Drums' arrangement='Riff' strips='4'"
      " master='1' contains='role=master' absent='Conductor'/>" },
    { "assert-mixer-layout",
      "<assert-mixer-layout paneWidth='640' paneHeight='180' stripWidth='60'"
      " maxCrushed='0' maxOverlap='0' scrollNeeded='1'"
      " minFaderPct='40' contains='worst=-'/>" },
    { "mixer-strip-toggle",
      "<mixer-strip-toggle track='Drums' arrangement='Riff' control='solo'"
      " on='true'/>" },
    { "mixer-meter-tick",
      "<mixer-meter-tick arrangement='Riff' position='48000' live='false'"
      " requestPages='false' nowMs='1234' hidden='true' advanceMs='4000'/>" },
    { "mixer-strip-set",
      "<mixer-strip-set track='Drums' arrangement='Riff' control='fader'"
      " gesture='double-click' value='-6.5'/>" },
    { "mixer-strip-menu",
      "<mixer-strip-menu track='Drums' arrangement='Riff'"
      " command='ungroup-track' expect='false'/>" },

    // --- the detail-pane verbs (fix/detail-pane-layout) ---------------------
    { "assert-track-detail-layout",
      "<assert-track-detail-layout trackPath='1,0' panelWidth='280'"
      " panelHeight='240' maxCrushed='0' maxOverlap='0'"
      " contains='scrollNeeded=1'/>" },
    { "double-click-control",
      "<double-click-control control='clip-volume' trackPath='0,1'/>" },
    // QBX-467/468: an add gesture on the real Track Detail panel.
    { "track-detail-add-gesture",
      "<track-detail-add-gesture trackPath='$master' gesture='effect-button'"
      " panelWidth='300' panelHeight='420' expectOpened='1' kind='effects'/>" },

    // --- QBX-102: the named UI fonts and the Track Detail sections ----------
    { "assert-ui-fonts",
      "<assert-ui-fonts trackPath='1,0' contains='headSmall=1' absent='strip=-1'/>" },
    { "track-detail-section",
      "<track-detail-section trackPath='1,0' section='sliders' collapsed='0'/>" },
    { "assert-track-detail-sections",
      "<assert-track-detail-sections trackPath='1,0' contains='feelflow=1'"
      " absent='plugins=1'/>" },

    // --- QBX-243: the arranger's transpose keys and the clip properties dock
    { "nudge-clip-pitch", "<nudge-clip-pitch cents='-10'/>" },
    { "assert-clip-properties",
      "<assert-clip-properties contains='clips=1' absent='page=none'/>" },

    // --- the automation UI verbs (proposal 37 P6) ---------------------------
    // `take` rather than `slotIndex` here, because a `cut:` target is the one
    // that has takes; the slot half is covered by the write-tick row below.
    // toTime/toValue are written only when the element carried either, so the
    // fixture must set both or the pair would legitimately not come back.
    { "drag-automation-point",
      "<drag-automation-point owner='0,1' target='cut:Gain' take='1'"
      " time='48000' value='0.25' toTime='96000' toValue='0.75'"
      " modifiers='ctrl+alt'/>" },
    // `time` and `release` are both written only when set, so both are here.
    { "automation-write-tick",
      "<automation-write-tick owner='0' target='param:1' slotIndex='2'"
      " value='0.5' time='24000' release='1'/>" },
    // set-lane-view writes each half only when it was asked for, and the
    // automation half needs its three attributes together. secondWidth/
    // scrollX (fix/track-list-polish m) are written only when > 0 / >= 0.
    { "set-lane-view",
      "<set-lane-view trackHeight='140' topRow='2' laneScaleRow='0'"
      " laneScale='2.5' toggleTakesRow='1' automationTrack='0,1'"
      " automationTarget='param:3' automationSlot='2' showAutomation='1'"
      " clipEnvelopes='1' secondWidth='45.5' scrollX='123456'/>" },
    { "assert-lane-alignment",
      "<assert-lane-alignment grabPng='lanes.png' grabWidth='900'"
      " grabHeight='700'/>" },
    // fix/track-list-polish (m): every attribute is written only when it was
    // given (collapsed >= 0, secondWidth >= 0, scrollX >= 0), so the fixture
    // gives all three.
    // Proposal 09: the arrangement verbs. extract-arrangement writes placeAt
    // only when >= 0 and snippets only when OFF, so the fixture gives both.
    { "create-arrangement",   "<create-arrangement name='Drums'/>" },
    { "remove-arrangement",   "<remove-arrangement name='Drums'/>" },
    { "extract-arrangement",
      "<extract-arrangement trackPaths='0;2,1' rangeStart='48000'"
      " rangeEnd='192000' name='Drums' window='range' placeAt='96000'"
      " snippets='0'/>" },
    { "dissolve-arrangement",
      "<dissolve-arrangement name='Drums' restorePlan='@0;1@2'/>" },
    { "assert-tab-set",
      "<assert-tab-set names='Arrangement,Drums' active='Drums'/>" },
    { "assert-view-playhead",
      "<assert-view-playhead root='Drums' frame='24000' sounding='true' tolerance='0' inView='true'/>" },
    { "assert-arrangements",
      "<assert-arrangements names='Bass,Drums' trackCounts='1,2'/>" },
    { "assert-ref-count",
      "<assert-ref-count arrangement='Drums' refs='2'/>" },
    { "assert-signal-receivers",
      "<assert-signal-receivers signals='app.globalLocatorMoved,settings.changed' since='before' delta='-1'/>" },
    // The root-qualified spellings (D21): a qualifier must survive the round
    // trip, and a BARE path must come back bare -- that second half is what
    // keeps every pre-existing case and project file byte-unchanged.
    { "create-asset",
      "<create-asset container='Drums:1' startOffset='0' duration='96000'"
      " assetName='Section'/>" },
    { "place-asset",
      "<place-asset assetName='Section' trackPath='Drums:0' timePos='0'/>" },
    // Proposal 56 Q3 (QBX-266): rename-asset, its own inverse.
    { "rename-asset",
      "<rename-asset assetName='Section' newName='Verse'/>" },
    // Proposal 41 M2: pack-clips/unpack-clips/duplicate-asset-here. `clips`
    // carries a single leading root qualifier over a semicolon list -- the
    // fixture pins that only ONE ':' appears, not one per token.
    { "pack-clips",
      "<pack-clips clips='Drums:0,0;0,1;0,2' name='Riff'/>" },
    { "unpack-clips",
      "<unpack-clips clip='Drums:0,3'/>" },
    { "duplicate-asset-here",
      "<duplicate-asset-here clip='Drums:0,3' name='Riff copy'/>" },
    // pack-selection: the multi-lane partition ABOVE pack-clips (the
    // arranger's "Pack clips into fragment" menu item). Same `clips`
    // spelling, deliberately no `name` -- one name cannot serve N lanes, so
    // each lane's fragment takes pack-clips' generated "<lane name> N".
    { "pack-selection",
      "<pack-selection clips='Drums:0,0;0,1;1,0;1,1'/>" },
    // Proposal 41 M8 gate: delete-fragment-clip addresses a clip nested
    // INSIDE a fragment with the asset-name-qualified spelling M2b gave
    // splacements::rootNamed() ("Riff:0"). restore-fragment-clip, its
    // inverse, is live-only (readXml returns false, like
    // SRestoreContainerClipAction) and deliberately absent from this table.
    { "delete-fragment-clip",
      "<delete-fragment-clip clip='Riff:0'/>" },
    { "assert-lane-view",
      "<assert-lane-view trackPath='0,1' collapsed='1' secondWidth='45.5'"
      " scrollX='123456' hScroll='123456'/>" },
    // QBX-423: written only when set, as "1".
    { "assert-lane-view",
      "<assert-lane-view hScrollAgrees='1'/>" },
    // Proposal 46 M3: the three that joined `collapsed` on STrack. Written
    // only when checked, and `automation` is written whenever it was GIVEN --
    // the empty string is a legitimate expectation ("no automation lane"),
    // which a written-only-when-non-empty rule could not express.
    { "assert-lane-view",
      "<assert-lane-view trackPath='0' laneScale='2.5' takesExpanded='1'"
      " automation='self:Volume;param:12@0'/>" },
    { "assert-lane-view",
      "<assert-lane-view trackPath='0' takesExpanded='0' automation=''/>" },
    // fix/track-list-polish (l): both bounds are written only when >= 0.
    { "assert-scroll-range",
      "<assert-scroll-range expectFullyVisible='true' expectMaxAtLeast='1'"
      " expectMaxAtMost='4'/>" },
    // --- the folder-sum preview verbs (proposal 39) -------------------------
    // assert-envelope writes trackPath / snapshot / compareTo only when set,
    // and the childSum half of it is unreachable from a default instance.
    { "assert-envelope",
      "<assert-envelope clip='0,0' trackPath='0,1' mode='childSum'"
      " start='48000' length='96000' width='32' column='4' min='-25' max='25'"
      " tolerance='2' expectEmpty='false' snapshot='a' compareTo='b'/>" },
    // Every grab attribute is written only when given, `contains` likewise.
    { "assert-lane-overlay",
      "<assert-lane-overlay trackPath='0,1' expectOverlay='false'"
      " minPixels='200' grabWidth='900' grabHeight='700'"
      " grabPng='folder.png' contains='row=0'/>" },
    // Every optional bound is written only when >= 0; trackPath/takeRow and
    // the two tolerances are always written.
    { "assert-take-lane",
      "<assert-take-lane trackPath='0,1' takeRow='1' grabWidth='900'"
      " grabHeight='700' grabPng='take.png' contains='row=2' minGapCols='10'"
      " maxGapCols='400' gapRuns='1' firstGapStartPct='25'"
      " firstGapEndPct='50' pctTolerance='4' minWaveMeanPct='20'"
      " maxWaveMeanPct='80' spanFirst='0' spanLast='399' spanTolerance='3'/>" },
    // The relative pan trio is written only when set, so the fixture names all
    // three alongside the absolute pair.
    { "assert-lane-view",
      "<assert-lane-view trackPath='0,1' collapsed='1' secondWidth='1000'"
      " scrollX='2580' snapshot='held' compareTo='held' minScrollX='1'/>" },
    // ABSOLUTE, so both attributes are always written.
    { "collapse-track",
      "<collapse-track trackPath='0,1' collapsed='0'/>" },

    // timebase is written only when non-empty.
    // --- the MIDI-out verbs (proposal 37 P7b) -------------------------------
    // port/kind are written only when non-empty and `at` only when it was
    // given, so the fixture sets all three plus every numeric attribute.
    // maxLagMs (proposal 21 L2 AC5) is written only when >= 0, so it belongs
    // in the one fixture rather than in a second element.
    { "assert-midi-out",
      "<assert-midi-out port='capture' kind='noteon' channel='2' key='60'"
      " cc='7' value='100' at='-9600' tolerance='2048' count='1'"
      " minCount='1' maxCount='2' index='0' maxLagMs='5'/>" },
    // minCount is written only when non-zero.
    { "dump-midi-capture",
      "<dump-midi-capture filename='midi_out.txt' minCount='6'/>" },
    { "assert-mixing-options",
      "<assert-mixing-options contains='soloScope=' soloScope='global'"
      " monitorArming='armed-only' masterSide='left'/>" },
    // QBX-136. Written only when given.
    { "set-mixing-options", "<set-mixing-options masterSide='left'/>" },
    // QBX-457: the loopback measurement's input. measure and press are
    // written only when not their defaults.
    { "set-audio-options",
      "<set-audio-options outputDevice='capture' inputDevice='capture'"
      " loopbackInput='9' measure='1' contains='measured=found'"
      " absent='measured=refused' press='ok'/>" },
    // QBX-435: the Plugins page's state-mark window.
    { "assert-plugin-options",
      "<assert-plugin-options contains='stateMarkDebounceMs=250'/>" },
    { "set-plugin-options", "<set-plugin-options stateMarkDebounceMs='1000'/>" },
    { "assert-midi-options",
      "<assert-midi-options contains='backend=capture' absent='virtual=no'"
      " outputPorts='1' inputPorts='1'/>" },
    // ...read after the capture device moved while the dialog was open (QBX-386).
    { "assert-midi-options",
      "<assert-midi-options outputPorts='-1' inputPorts='1' absent='id=capture'"
      " whileOpenPort='capture' whileOpenState='gone' waitMs='1500'/>" },
    { "set-option", "<set-option key='midi/outOffsetMs' value='120'/>" },
    // QBX-387. device/running are written only when given.
    { "set-output-device", "<set-output-device id='capture-b'/>" },
    { "assert-output-device",
      "<assert-output-device requestedRate='48000' opens='2' device='capture-b'"
      " running='1'/>" },
    // QBX-350. Both attributes are written only when given.
    { "assert-render-dialog",
      "<assert-render-dialog contains='extent=selection' absent='start=0.000000'/>" },
    // QBX-341. Every attribute is always written.
    { "midi-out-emit",
      "<midi-out-emit trackPath='0' kind='chase' key='62' velocity='0.3'"
      " channel='1'/>" },
    // QBX-192. Every attribute of both is written only when given, so the
    // fixtures name all of them (press, QBX-365, only when not "page").
    { "assert-recording-options",
      "<assert-recording-options contains='autoFadeMs=3.0' absent='page=Audio'"
      " initialPage='8'/>" },
    { "set-recording-options",
      "<set-recording-options autoFadeMs='5' recordMode='overdub'"
      " locatorAfterRecord='stay' expandOnLanding='armed' press='ok'/>" },
    // QBX-326. Optional attributes are written only when given, so the
    // fixtures name all of them.
    { "set-property",
      "<set-property key='autoFadeMs' value='[6]' undoable='1'/>" },
    { "assert-project-settings",
      "<assert-project-settings contains='autoFadeMs=6.0' absent='dirty=autoFadeMs'"
      " initialPage='2'/>" },
    { "set-project-settings",
      "<set-project-settings autoFadeMs='5' deviceAtProjectRate='false'"
      " recordMode='overdub' snapToGrid='false' gridVisible='false'"
      " rulerMode='time' button='ok'/>" },
    { "assert-project-surfaces",
      "<assert-project-surfaces contains='snap=1' absent='settingsEnabled=0'"
      " noProject='1'/>" },
    { "project-surface-trigger", "<project-surface-trigger item='snap'/>" },
    // --- the MIDI-in verbs (proposal 21 L0) ---------------------------------
    // The field form and the raw-bytes form are exclusive (bytes= suppresses
    // the fields on write), so the fixture uses the field form plus cc, and
    // atFrame is written only when it was given.
    { "midi-in-event",
      "<midi-in-event kind='cc' key='60' velocity='100' channel='2' cc='7'"
      " atFrame='48000' timeoutMs='5000'/>" },
    { "midi-in-replay",
      "<midi-in-replay filePath='perf.mid' track='1' channel='3'"
      " startFrame='96000' timeoutMs='5000'/>" },
    // QBX-386: the capture port's simulated device.
    { "midi-in-port-state", "<midi-in-port-state port='capture' state='gone'/>" },
    { "wait-ms", "<wait-ms ms='3600'/>" },

    // assert-plugin-browser (QBX-78). `plugins`, `filter`, `format`,
    // `reopenPlugins` and `stored` are all written ONLY when set, so the
    // default instance this file audits without a fixture compares equal on
    // five attributes neither side writes — the vacuous shape point 2 of the
    // header is about. `format` and `stored` are the two that must survive as
    // a PRESENCE and not just as a value: both read `hasAttribute`, because
    // "do not touch the combo" and "select All" are different instructions and
    // an empty string cannot say which.
    { "assert-plugin-browser",
      "<assert-plugin-browser plugins='Mangrove:clap:Nassau:2/2:fx'"
      " kind='effects' filter='mang' format='clap' expectSelect='1'"
      " reopen='1' reopenPlugins='Looper:tw:Nassau:2/2:fx' stored='clap'"
      " contains='format=clap' absent='vst3'/>" },
    // plugin-row-command (QBX-201). `trackPath` is written only when set, so
    // the fixture names it; the rest round-trip from their defaults, and the
    // row gives every one a NON-default value so an unread attribute cannot
    // hide behind the default it was compared against.
    { "plugin-row-command",
      "<plugin-row-command trackPath='0,1' trackIndex='2' slotIndex='1'"
      " command='remove' gesture='double-click' compact='0' expect='0'/>" },
    // --- the media-browser verbs (proposal 38 gate 2) -----------------------
    // Two of the six REJECT a default element on purpose (a path verb with
    // neither a path nor an expand, and a drag naming neither a row nor a
    // name, are case bugs rather than defaults), so they need a fixture to be
    // audited at all. The other four round-trip from their defaults, and the
    // rows below give them non-default values so an unread attribute cannot
    // hide behind one.
    // assert-extern-files REJECTS an element that asserts nothing (all three
    // counts default to -1 = "do not check"), so it needs a fixture to be
    // audited at all — and every attribute is written only when >= 0, so the
    // fixture has to name all three or an unread one would hide behind a
    // default. collect-external-media round-trips from its defaults, but the
    // same "written only when >= 0" rule applies, so it gets a row too.
    { "assert-extern-files",
      "<assert-extern-files count='3' missing='1' external='2'/>" },
    { "collect-external-media",
      "<collect-external-media expectCopied='2' expectMissing='1'"
      " expectFailed='0'/>" },
    // Plan 59 V3 (QBX-360): export-bundle and export-sampler-program REJECT
    // an element without a path; bundle-media-into-vault's `into` is written
    // only when set, so it gets a row too.
    { "export-bundle",
      "<export-bundle path='../out/bundle/song.qxp'/>" },
    { "export-sampler-program",
      "<export-sampler-program trackPath='Drums:0' slotIndex='1' path='kit/Kit.xml'/>" },
    { "bundle-media-into-vault",
      "<bundle-media-into-vault into='Imported/Bundle'/>" },
    // Plan 59 V4 (QBX-361): add-to-vault rejects an element with neither a
    // path nor a layer (the layer form is the lane-addressed one, below);
    // import-into-vault one without a path; convert-outside-media one without
    // a <file> child; write-test-zip one without path and from.
    { "add-to-vault",
      "<add-to-vault trackPath='Drums:0' slotIndex='1' layer='3' into='Kits/In' reference='1'/>" },
    { "import-into-vault",
      "<import-into-vault path='in/My Kit.zip' into='Kits'/>" },
    // QBX-373: import-into-project rejects an element without a path, and
    // drop-files one without a target or paths.
    { "import-into-project",
      "<import-into-project path='in/My Kit.zip'/>" },
    { "drop-files",
      "<drop-files target='media-browser' paths='in/My Kit.zip;in/b.zip' answer='yes'"
      " expect='refused' waitMs='3000'/>" },
    // QBX-376: the arranger and sampler-editor targets, and their addresses.
    { "drop-files",
      "<drop-files target='sampler-editor' paths='in/My Kit.zip' trackPath='Drums:0'"
      " slotIndex='1' at='map:40:100' timePos='96000' expect='refused'/>" },
    { "convert-outside-media",
      "<convert-outside-media into='Inbox'><file path='a/kick.wav' to='vault'/>"
      "<file path='b/snare.wav' to='project'/></convert-outside-media>" },
    { "write-test-zip",
      "<write-test-zip path='in/My Kit.zip' from='kit' prefix='My Kit/' deflate='0'"
      " deflate64='Tom.wav' encrypted='Clap.wav;Rim.wav'/>" },
    { "media-browser-source",
      "<media-browser-source sourceId='local' waitMs='3000'/>" },
    { "media-browser-path",
      "<media-browser-path path='../media/lib' expand='sub' expandIndex='3'"
      " waitMs='3000'/>" },
    { "media-browser-search",
      "<media-browser-search needle='kick' recursive='1' waitMs='0'"
      " debounce='1'/>" },
    { "media-browser-filter",
      "<media-browser-filter categories='audio,midi' waitMs='3000'/>" },
    { "media-browser-drag",
      "<media-browser-drag row='2' name='kick.wav' trackPath='0,1'"
      " timePos='48000' modifiers='alt'/>" },
    { "media-browser-tag",
      "<media-browser-tag name='Kick 01.wav' tags='punchy,dusty'/>" },
    // QBX-370: media-browser-menu REJECTS an element naming no row or asking
    // nothing, so it needs a fixture; every attribute is non-default (text=,
    // QBX-372, is written only when present).
    { "media-browser-menu",
      "<media-browser-menu row='3' name='Trash' contains='Empty trash'"
      " absent='Restore' item='Empty trash' answer='no' text='dusty, lofi'"
      " expect='refused' waitMs='3000'/>" },
    // QBX-351 stage 3: the drum-kit flow's seams.
    { "drum-kit-queue",
      "<drum-kit-queue folder='kit/Test Kit' answer='no' reset='1' destination='vault'/>" },
    { "assert-drum-kit-report",
      "<assert-drum-kit-report open='1' asked='0' contains='|rows=4|' absent='notes.txt'"
      " question='plays 1 zone' message='Kept the program' destinationAsked='My Kit.zip'/>" },
    { "assert-media-browser",
      "<assert-media-browser contains='rows=4' absent='notes.txt'"
      " rowCount='4' truncated='0' mode='browse' waitMs='2000'/>" },
    { "media-test-source",
      "<media-test-source delayMs='400' failPath='broken' reset='1'"
      " clearCache='1'/>" },
    { "media-drop-wait",
      "<media-drop-wait waitMs='9000' placed='2' failed='1' abandoned='1'"
      " fetches='3'/>" },

    // --- Nextcloud accounts / Options -> Media (proposal 38 gate 5b) --------
    // set-media-account and remove-media-account both REJECT a default
    // element (no accountId=), so they need a fixture to be audited at all.
    { "set-media-account",
      "<set-media-account accountId='qxatest' url='https://cloud.example.com/'"
      " user='qxauser' password='s3cret' remember='0' expectOk='0'/>" },
    { "remove-media-account",
      "<remove-media-account accountId='qxatest'/>" },
    { "media-test-connection",
      "<media-test-connection url='https://cloud.example.com/' user='qxauser'"
      " password='s3cret' useStub='401' expectContains='401'"
      " expectAbsent='200'/>" },
    { "media-account-redaction-drive",
      "<media-account-redaction-drive accountId='qxatest' user='qxauser'"
      " password='s3cret' remember='0'/>" },
    { "assert-media-options",
      "<assert-media-options contains='accounts=1' absent='foo'"
      " accountCount='1' initialPage='2'/>" },
    // AC-b1: the "no explicit page" default is -2 and is written only when
    // the attribute was actually given (it means "omit the ctor argument
    // entirely" -- see the header), which this fixture exercises by giving
    // one; -2's own round trip (attribute absent both times) is covered by
    // every OTHER assert-media-options fixture in the suite that omits it.
    { "close-options-dialog",
      "<close-options-dialog page='2' result='cancel'/>" },
    { "assert-settings-file",
      "<assert-settings-file contains='foo' absent='bar'/>" },
    // QBX-127. One attribute, written unconditionally.
    { "settings-remove",
      "<settings-remove key='pluginui/editorGeometry/clap:tw.test.clap.gui'/>" },
    // Proposal 46 M1/M2. Both attributes are written unconditionally, so one
    // fixture per truth value is not needed -- but the (false,false) pair is
    // the SUPPRESSION assertion and is the reason the two are independent
    // rather than one flag.
    { "save-window-layout",
      "<save-window-layout force='true' expectWritten='true'/>" },
    { "save-window-layout",
      "<save-window-layout force='false' expectWritten='false'/>" },
    // QBX-294. windowState/expectStored are written only when given, so the
    // two fixtures above round-trip without them and this one with both.
    { "save-window-layout",
      "<save-window-layout force='true' expectWritten='true'"
      " windowState='fullscreen' expectStored='maximized'/>" },
    { "restore-window-layout",
      "<restore-window-layout seed='report' expectState='maximized'/>" },
    // GATE 5c, + gate 6's expectAuth. Every attribute is written
    // unconditionally, so the fixture declares all nine -- including the two
    // whose defaults are non-empty.
    { "media-webdav-stub",
      "<media-webdav-stub action='start' fixtureDir='../media/lib'"
      " accountId='qxastub' user='qxauser' password='qxapass' remember='0'"
      " fault='401' faultPath='protected'"
      " expectAuth='Basic cXhhdXNlcjpxeGFwYXNz'/>" },

    { "assert-clip-window",
      "<assert-clip-window clip='1,0' startTime='96000' duration='192000'"
      " loopLength='24000' startOffset='4800' timebase='beats' take='1'/>" },

    // --- the send TAP verbs (proposal 47 M0) -------------------------------
    // All three write `track` and `dest` unconditionally and readXml() refuses
    // a pair with either missing -- a send with no source or no destination is
    // not a thing -- so each needs a fixture to enter the audit at all.
    // set-send writes level/pre/enabled only when they were GIVEN (the
    // set-lane-view shape), so its fixture gives all three or two of them
    // would never be round-tripped.
    // --- the return-track verbs (proposal 55 M2). `name` and `at` are written
    // only when given, so the fixture gives both.
    { "add-return-track",
      "<add-return-track trackPath='0' slot='1' bus='2' name='Kick' at='3'/>" },
    { "set-return-source",
      "<set-return-source trackPath='2' sourcePath='0' slot='1' bus='2'/>" },
    { "clear-return-source",
      "<clear-return-source trackPath='2'/>" },
    // QBX-283: the asset capture hold's test verbs.
    { "set-capture-gate",    "<set-capture-gate assetName='A' ready='false'/>" },
    { "assert-capture-hold", "<assert-capture-hold assetName='A' held='1' heldFor='0'/>" },
    { "assert-return-track",
      "<assert-return-track trackPath='1' isReturn='1' source='0' slot='0' bus='1'"
      " routed='1' mapping='mapping=copy' mask='2'/>" },
    // --- the sidechain verbs (proposal 55 M4). `tap` is written only when
    // given, so the fixture gives it.
    { "set-plugin-sidechain",
      "<set-plugin-sidechain trackPath='0' slot='1' source='$send:Verb' tap='post'/>" },
    // QBX-225: move and copy an insert, and the drag that submits them. Both
    // verbs REJECT an element naming no destination, so they need a fixture;
    // the drag's rows give every attribute a non-default value.
    { "move-plugin",
      "<move-plugin trackPath='Drums:0' slotIndex='2' destTrack='$send:Verb' destIndex='1'/>" },
    { "copy-plugin",
      "<copy-plugin trackPath='0,1' slotIndex='1' destTrack='$master' destIndex='0'/>" },
    { "plugin-strip-drag",
      "<plugin-strip-drag trackPath='0' slotIndex='1' destTrack='2' destSlot='0'"
      " copy='1' compact='1' expect='0'/>" },
    { "clear-plugin-sidechain",
      "<clear-plugin-sidechain trackPath='0' slot='1'/>" },
    // proposal 60 M1 (QBX-406): a NON-default slot and own, so a readXml that
    // dropped either would not round-trip.
    { "assert-path-latency",
      "<assert-path-latency trackPath='1' slot='0' own='1000'/>" },
    // proposal 60 M3 (QBX-407): non-default slotIndex, count and both
    // substrings, so a readXml that dropped any would not round-trip.
    { "assert-plugin-latency",
      "<assert-plugin-latency trackPath='1' slotIndex='2' contains='cached=480|'"
      " absent='|changes=0|'/>" },
    { "plugin-reset-storm",
      "<plugin-reset-storm trackPath='1' slotIndex='2' count='7' idleMs='300'/>" },
    // proposal 60 M8 (QBX-413): both substrings, so a readXml that dropped
    // either would not round-trip.
    { "assert-playback-readahead",
      "<assert-playback-readahead contains='readAhead=480|' absent='|flips=0|'/>" },
    { "assert-plugin-sidechain",
      "<assert-plugin-sidechain trackPath='0' slot='1' keyed='1' source='2' tap='pre'"
      " wired='1' mapping='mapping=copy'/>" },
    { "add-send",
      "<add-send track='1' dest='Reverb' level='-6' pre='false'"
      " enabled='true'/>" },
    { "remove-send", "<remove-send track='1' dest='Reverb'/>" },
    { "set-send",
      "<set-send track='1' dest='Reverb' level='-3' pre='true'"
      " enabled='false'/>" },
    // count/level are written only when set, and `dest` gates the per-tap
    // assertions, so the fixture declares every one of them.
    { "assert-sends",
      "<assert-sends track='1' count='2' dest='Reverb' level='-6'"
      " pre='false' enabled='true' absent='false'/>" },
    // count / wired / index / level are each written only when given, so the
    // fixture declares all four.
    { "assert-send-inputs",
      "<assert-send-inputs lane='Reverb' count='2' wired='1' index='0'"
      " level='-6'/>" },
    // rows / contains / absent are written only when given; the fixture gives
    // all three so none escapes the audit.
    { "assert-send-strip",
      "<assert-send-strip trackPath='1' rows='2' contains='lane=Reverb'"
      " absent='lane=Delay'/>" },
    { "send-strip-set",
      "<send-strip-set trackPath='1' lane='Reverb' control='level'"
      " value='-6'/>" },
    // QBX-451: the non-default mode, so `mode` is gated as written back.
    { "set-arm-interleave",
      "<set-arm-interleave trackPath='0,1' position='393216' mode='replan'/>" },
};

const char *fixtureFor(const QString &verb)
{
    for (const Fixture &f : kFixtures) {
        if (verb == QLatin1String(f.verb)) return f.xml;
    }
    return nullptr;
}

// Two attribute values are equivalent if they are the same string, or the same
// number. Writers normalize ("0.09" is written back as "0.090000"), and that is
// not a round-trip defect.
bool attrEquivalent(const QString &a, const QString &b)
{
    if (a == b) return true;
    bool okA = false, okB = false;
    const double da = a.toDouble(&okA);
    const double db = b.toDouble(&okB);
    return okA && okB && std::fabs(da - db) <= 1e-12 * (1.0 + std::fabs(da));
}

void writeTo(SAction *action, QDomDocument &doc, QDomElement &elem)
{
    elem = doc.createElement(action->name());
    if (action->formatVersion() != 1) {
        elem.setAttribute("version", action->formatVersion());
    }
    action->writeXml(elem);
    doc.appendChild(elem);
}

bool testActionRoundTrip(const QString &actionName, QString &error)
{
    SActionRegistry &registry = SActionRegistry::instance();

    // Create a default instance.
    SAction *action1 = registry.create(actionName);
    if (!action1) {
        error = QString("Failed to create action: %1").arg(actionName);
        return false;
    }

    // Load the representative fixture, when there is one.
    QDomDocument fixtureDoc;
    QDomElement fixtureElem;
    if (const char *xml = fixtureFor(actionName)) {
        // Qt 6.5 introduced QDomDocument::ParseResult and deprecated the
        // out-parameter overloads; Ubuntu 24.04 ships Qt 6.4.2, and
        // docs/BUILD.md names a Debian/Ubuntu qt6-base-dev prefix as
        // supported. Both spellings therefore have to compile -- this was the
        // ONLY site in the tree using the 6.5 API (every other setContent call
        // uses an overload present in both), so one guard restores the build
        // on the older prefix.
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        const QDomDocument::ParseResult parsed =
            fixtureDoc.setContent(QString::fromLatin1(xml));
        const bool    parseOk  = bool(parsed);
        const QString parseErr = parsed.errorMessage;
        const auto    parseLine = parsed.errorLine;
        const auto    parseCol  = parsed.errorColumn;
#else
        QString    parseErr;
        int        parseLine = 0, parseCol = 0;
        const bool parseOk = fixtureDoc.setContent(QString::fromLatin1(xml),
                                                   &parseErr, &parseLine, &parseCol);
#endif
        if (!parseOk) {
            error = QString("Fixture for %1 is not well-formed XML at %2:%3: %4")
                        .arg(actionName)
                        .arg(parseLine)
                        .arg(parseCol)
                        .arg(parseErr);
            delete action1;
            return false;
        }
        fixtureElem = fixtureDoc.documentElement();
        if (!action1->readXml(fixtureElem, action1->formatVersion())) {
            error = QString("%1 rejected its own fixture").arg(actionName);
            delete action1;
            return false;
        }
    }

    // Serialize (action 1).
    QDomDocument doc1;
    QDomElement elem1;
    writeTo(action1, doc1, elem1);

    // Every attribute the fixture declared must have survived readXml+writeXml.
    if (!fixtureElem.isNull()) {
        const QDomNamedNodeMap attrs = fixtureElem.attributes();
        for (int i = 0; i < attrs.count(); ++i) {
            const QDomNode node = attrs.item(i);
            const QString key = node.nodeName();
            const QString want = node.nodeValue();
            if (!elem1.hasAttribute(key)) {
                error = QString("%1: attribute '%2' from the fixture is not "
                                "written back at all (readXml ignores it?)")
                            .arg(actionName, key);
                delete action1;
                return false;
            }
            const QString got = elem1.attribute(key);
            if (!attrEquivalent(want, got)) {
                error = QString("%1: attribute '%2' round-tripped as '%3', "
                                "expected '%4'")
                            .arg(actionName, key, got, want);
                delete action1;
                return false;
            }
        }
    }

    // Deserialize to a new action (action 2).
    SAction *action2 = registry.createFromXml(elem1);
    if (!action2) {
        error = QString("Failed to deserialize action from XML: %1").arg(actionName);
        delete action1;
        return false;
    }

    // Serialize action 2 to XML.
    QDomDocument doc2;
    QDomElement elem2;
    writeTo(action2, doc2, elem2);

    const QString xml1Str = doc1.toString();
    const QString xml2Str = doc2.toString();

    delete action1;
    delete action2;

    if (xml1Str != xml2Str) {
        error = QString("Round-trip mismatch for %1:\nFirst:  %2\nSecond: %3")
            .arg(actionName, xml1Str, xml2Str);
        return false;
    }

    return true;
}


// ---------------------------------------------------------------------------
// THE ENUMERATED SYSTEM-LANE VERB TABLE (proposal 45 AC5.6, D6).
//
// WHY A TABLE AT ALL. M5's policy is a BLACKLIST: a verb reaches a system lane
// unless something stops it. A blacklist is default-OPEN, so the failure mode
// is silent and arrives later - somebody adds a track-addressed verb, never
// thinks about the master, and it works on it. The proposal names that risk
// and asks for this mitigation by name: every track-addressed verb carries an
// explicit row, and a verb with no row FAILS THE SUITE rather than defaulting
// to "accepted".
//
// WHAT IT IS AND IS NOT. It records the DECISION, and it enforces that the set
// of decisions is COMPLETE and CURRENT. It cannot execute the decision - this
// binary is a registry test with no project, no mixer and no master lane - so
// the behaviour itself is gated by the qxa cases (master_refuses_clips,
// master_refuses_arm_and_structure, master_refuses_instrument,
// master_mute_audible). Two mechanisms, deliberately: the cases prove the
// verbs that HAVE been thought about behave, and this proves none has been
// forgotten.
//
// TRACK-ADDRESSED means the verb declares an attribute through which a script
// can name a lane. That is read off knownAttributes() at RUNTIME rather than
// from a hand-kept list, so a verb cannot escape the audit by not being
// noticed - only by not being track-addressed, which is the honest exemption.
const char *const kLaneAddressingAttrs[] = {
    "trackPath",    // the ordinary spelling
    "owner",        // the automation verbs (an owner may be a lane)
    "destTrack",    // move-clip / duplicate-clip destinations
    "source",       // move-track / reparent-track
    "destParent",   // reparent-track
};

enum LanePolicy {
    // The verb is REFUSED on a system lane, and a qxa case gates the refusal.
    Refuse,
    // The verb is ACCEPTED on a system lane, deliberately: the master fader,
    // the master insert chain, mute, the automation lanes, and every verb that
    // only READS.
    Accept,
    // The verb takes a lane-addressing attribute but the lane it names is not
    // a DESTINATION or a subject - it is a parent, a source of material being
    // taken away, or a scope. The policy question does not arise; the reason
    // is spelled out per row so "not applicable" can never be a shrug.
    NotApplicable,
    // Part of the verb is refused and part accepted -- e.g. insert-plugin (an
    // INSTRUMENT is refused, an effect accepted, AC5.3) and set-track-solo
    // (the master and conductor refused, a send accepted, QBX-398).
    Conditional,
};

struct LaneRow {
    const char *verb;
    LanePolicy  policy;
    const char *why;
};

const LaneRow kLaneRows[] = {
    // ===================== REFUSED (AC5.1: placement) =====================
    // Every one goes through splacements::placementLaneAt(), which refuses a
    // lane whose acceptsClips() is false and names it in the message.
    // Gate: master_refuses_clips.
    { "add-sample",            Refuse, "AC5.1 placement" },
    { "place-clip",            Refuse, "AC5.1 placement" },
    { "place-recording",       Refuse, "AC5.1 placement" },
    { "place-asset",           Refuse, "AC5.1 placement" },
    { "move-clip",             Refuse, "AC5.1 placement (the DESTINATION)" },
    { "duplicate-clip",        Refuse, "AC5.1 placement (the DESTINATION)" },
    // QBX-217: link-clip is duplicate-clip's sharing sibling and resolves its
    // destination through the same placementLaneAt, so it refuses a system
    // lane for the same reason and is gated in the same case.
    { "link-clip",             Refuse, "AC5.1 placement (the DESTINATION)" },
    { "insert-midi-clip",      Refuse, "AC5.1 placement" },
    { "place-midi-recording",  Refuse, "AC5.1 placement" },
    { "import-midi-file",      Refuse, "AC5.1 placement (explicit-track branch)" },

    // ============ REFUSED (AC5.2: live input, solo, structure) ============
    // Gate: master_refuses_arm_and_structure, which asserts the ANNOUNCEMENT as
    // well as the refusal -- for the structural three the message is the only
    // thing that bites, because they already refused by the childAt(-1)
    // accident described in their own source.
    { "arm-track",             Refuse, "AC5.2 no live input on a system lane" },
    // A record mode says how a RECORDING lands, and a system lane cannot be
    // armed -- so it belongs with the three AC5.2 refusals, not beside the
    // property setters that a master legitimately has (plan 53 M0).
    { "set-track-record-mode", Refuse,
      "AC5.2: a record mode is a recording property and nothing records onto a "
      "system lane; gate record_mode_master_refused" },
    { "set-monitor-mode",      Refuse, "AC5.2, every mode, not only 'on'" },
    { "set-track-input",       Refuse, "AC5.2 no live input on a system lane" },
    { "set-track-midi-output", Refuse, "AC5.2 the event feed is empty" },
    { "remove-track",          Refuse, "AC5.2 not the user's object" },
    { "move-track",            Refuse, "AC5.2 not the user's object" },
    { "reparent-track",        Refuse, "AC5.2 not the user's object (SOURCE)" },

    // ================== CONDITIONAL (AC5.3: instrument) ==================
    // QBX-398: refused where solo has no meaning (the master, the conductor:
    // splacements::refusesSolo), ACCEPTED on a send, where it is heard wet.
    { "set-track-solo",        Conditional,
      "QBX-398: the master and the conductor are refused; a send is accepted "
      "and soloed wet (solo-send-is-wet-only). Gates: "
      "master_refuses_arm_and_structure, solo_send_wet" },
    { "insert-plugin",         Conditional,
      "AC5.3: an INSTRUMENT is refused (empty event feed, and it would sit in "
      "front of the master chain); an ordinary EFFECT is accepted and is what "
      "M3's Closure path exists for. Gate: master_refuses_instrument" },

    // ======================= ACCEPTED, deliberately =======================
    // The master fader, the master chain, mute, and the automation that drives
    // them. These are the FEATURE; a policy that refused them would refuse the
    // reason system lanes were built.
    { "set-track-volume",      Accept, "AC4.4 the master fader; the CONDUCTOR is refused in the verb (no audio), as set-track-pan is. Gates: master_head_fader_heard, conductor_volume_refused" },
    { "assert-track-pan",      Accept, "read-only: it asserts a lane's stored pan, exactly as assert-track-volume asserts its fader" },
    { "set-track-pan",         Accept, "proposal 49 D2: master and send lanes are panned and HEARD; the CONDUCTOR is refused in the verb (no audio). Gate: track_pan_audible" },
    { "set-track-mute",        Accept, "AC5.4 heard through twGainStage. On the CONDUCTOR it is accepted on purpose where volume and pan are refused: mute is not purely an audio control, it also drives the lane/clip colour through strackcolormodifier, so refusing it would remove a visible behaviour rather than an inert one (QBX-114). Gate: master_mute_audible" },
    { "head-fader",            Accept, "the master head's own fader gesture (M4)" },
    { "fader-key",             Accept, "the same fader, by keyboard" },
    { "fader-drag",            Accept, "the same fader again, HELD (QBX-206)" },
    { "arranger-menu",         Accept,
      "QBX-207: the menu IS offered on a system lane (lane height, the "
      "automation picker), and the items that would place material are greyed "
      "there by acceptsClips() -- which this verb refuses to trigger, so the "
      "D6 policy is enforced by the menu rather than by excluding the verb" },
    { "assert-arranger-menu",  Accept,
      "read-only: it describes whatever that lane's menu offers, and a system "
      "lane showing `new-midi-clip=0` is exactly what a case wants to assert" },
    { "set-track-name",        Accept, "renaming a system lane is harmless and useful" },
    { "set-lane-hidden",       Accept,
      "M4/AC4.5, and it is the INVERSE of the others: this verb refuses a lane "
      "that is NOT a system lane" },
    { "collapse-track",        Accept, "view state, and the master lane has children" },
    { "remove-plugin",         Accept, "the master chain is editable (M3)" },
    { "reorder-plugin",        Accept, "the master chain is editable (M3)" },
    { "set-plugin-bypass",     Accept, "the master chain is editable (M3)" },
    { "set-plugin-param",      Accept, "the master chain is editable (M3)" },
    { "plugin-native-editor",  Accept, "a master insert has an editor like any other" },
    { "plugin-generic-editor", Accept, "a master insert has an editor like any other" },
    { "plugin-editor-set-param", Accept, "a master insert has an editor like any other" },
    // QBX-201. The row's menu is the insert chain's UI, and the master chain
    // is editable (M3) -- the same answer remove-plugin and set-plugin-bypass
    // already give, which is what this verb's items submit.
    { "plugin-row-command",    Accept, "the master chain is editable (M3)" },
    // QBX-225. An EFFECT may move or be copied onto or off a system lane's
    // chain, as insert-plugin accepts one there; an INSTRUMENT is refused onto
    // one in the verb (refuseSystemLane), as insert-plugin refuses it. Gate:
    // plugin_drag_refusals.
    { "move-plugin",           Conditional,
      "QBX-225: effects on any chain (M3); an INSTRUMENT is refused onto a "
      "system lane, as insert-plugin refuses one" },
    { "copy-plugin",           Conditional, "QBX-225: as move-plugin" },
    { "plugin-strip-drag",     Accept,
      "QBX-225: the drag's own seam; what it submits is move-plugin or "
      "copy-plugin, which carry the policy" },
    // Proposal 56 Q0. Not refused FOR THE LANE: it addresses a slot, and a
    // system lane can never hold the instrument it needs -- insert-plugin
    // refuses an instrument there (master_refuses_instrument) -- so on a
    // system lane it finds no NassauDigital instance and rejects on that.
    { "sampler-test-install",  Accept,
      "a test verb aimed at a NassauDigital slot, which a system lane cannot hold" },
    // QBX-451: a test seam that stales one page of the lane's render path and
    // demands the root page there; the ARM it waits for is arm-track's, which
    // refuses a system lane (AC5.2), so on one the seam simply never fires and
    // its `expect="fired"` fails.
    { "set-arm-interleave",     Accept,
      "a test seam; the arm it waits for refuses a system lane itself" },
    // Proposal 56 Q1, the same reasoning as sampler-test-install: each
    // addresses a NassauDigital slot's PROGRAM, and a system lane cannot hold
    // the instrument (master_refuses_instrument), so the shell's resolver
    // finds no NassauDigital instance there and the verb rejects on that.
    { "add-zone",               Accept, "edits a NassauDigital program, which a system lane cannot hold" },
    { "remove-zone",            Accept, "as add-zone" },
    { "reinsert-zone",          Accept, "as add-zone (remove-zone's inverse)" },
    { "add-layer",              Accept, "as add-zone" },
    { "remove-layer",           Accept, "as add-zone" },
    { "reinsert-layer",         Accept, "as add-zone (remove-layer's inverse)" },
    { "set-zone",               Accept, "as add-zone" },
    { "set-layer",              Accept, "as add-zone" },
    // Plan 59 V2 (QBX-359): a clip goes through add-sample (refused on a
    // system lane by placementLaneAt), a `layer` through set-layer (accepted,
    // as set-layer is).
    { "place-vault-item",       Conditional, "a clip as add-sample (refused), a layer as set-layer" },
    // Plan 59 V3 (QBX-360): reads a NassauDigital program and writes FILES;
    // the lane is never touched.
    { "export-sampler-program", Accept, "read-only on a NassauDigital program, which a system lane cannot hold; writes files" },
    // Plan 59 V4 (QBX-361): the layer form reads which file a NassauDigital
    // layer plays (a system lane cannot hold one) and rewrites references.
    { "add-to-vault",           Accept, "reads a NassauDigital layer's file, which a system lane cannot hold; the lane is never touched" },
    { "set-sampler-program",    Accept, "as add-zone" },
    { "restore-sampler-values", Accept, "as add-zone (the set verbs' inverse)" },
    { "select-zones",           Accept, "as add-zone; selection only" },
    { "assert-sampler-program", Accept, "read-only" },
    // Proposal 56 Q2: aimed at a NassauDigital program as the Q1 verbs are.
    { "set-sampler-render-gate", Accept, "a test seam on a NassauDigital program, which a system lane cannot hold" },
    { "assert-sampler-layer",   Accept, "read-only" },
    { "wait-sampler-generations", Accept, "waits on a NassauDigital program, which a system lane cannot hold" },
    // Proposal 56 Q6: aimed at a NassauDigital program as the Q1 verbs are.
    { "set-sampler-view",         Accept, "as add-zone; instance state only" },
    { "set-sampler-record-input", Accept, "as add-zone; instance state only" },
    { "set-pad-key",              Accept, "as add-zone; edits the program's <Pads> table" },
    { "set-sampler-library",      Accept, "as add-zone; the instance's program becomes a library's" },
    { "rebase-sampler-library",   Accept, "as add-zone; accepts the library's base" },
    { "hide-pad",                 Accept, "as add-zone; hides a library's pad row in the overlay" },
    { "exchange-zone-keys",       Accept, "as add-zone; moves zones' keys in a NassauDigital program" },
    { "flatten-sampler-library",  Accept, "as add-zone; the library instance becomes a program of its own" },
    { "restore-sampler-state",    Accept, "as add-zone (the library verbs' inverse)" },
    { "map-drum-folder",          Accept, "as add-zone; replaces a NassauDigital program, which a system lane cannot hold" },
    { "assert-drum-map",          Accept, "read-only" },
    { "place-sampler-recording",  Accept, "lands in a NassauDigital program, which a system lane cannot hold; never on the lane" },
    { "assert-sampler-recording-level", Accept, "read-only" },
    // Proposal 56 Q7 (QBX-279): the editor's seams, aimed at a NassauDigital
    // slot, which a system lane cannot hold.
    { "sampler-editor",        Accept, "drives the editor of a NassauDigital slot, which a system lane cannot hold; what a gesture submits is a verb with its own row" },
    { "assert-sampler-editor", Accept, "read-only" },
    { "sampler-hold-keys",     Accept, "injects into the device input and drains a NassauDigital editor's tap; a system lane holds no such editor" },
    { "add-automation-lane",   Accept, "AC5.4 self:Muted; and self:Volume on the master fader" },
    { "remove-automation-lane", Accept, "the inverse of the above" },
    { "add-automation-point",  Accept, "AC5.4. Gate: master_mute_audible" },
    { "remove-automation-point", Accept, "the inverse of the above" },
    { "move-automation-point", Accept, "editing a lane that is legitimately there" },
    { "drag-automation-point", Accept, "the UI gesture for the above" },
    { "set-automation-points", Accept, "one gesture commits through this" },
    { "set-automation-mode",   Accept, "a master lane may be Read/Trim/Touch/..." },
    { "automation-write-tick", Accept, "a write pass over a master lane" },

    // --- the assert-* family: READ-ONLY, so the policy question does not
    // arise. They are listed rather than exempted as a class, because
    // "assert-" is a naming convention and a convention is not a guarantee;
    // a row per verb is what makes the audit's coverage checkable.
    { "assert-automation-value",   Accept, "read-only" },
    { "assert-playhead-edit",      Accept, "read-only" },
    { "assert-record-mode",        Accept, "read-only" },
    { "assert-envelope",           Accept, "read-only" },
    { "assert-feel-flow-panel",    Accept, "read-only" },
    { "assert-feel-flow-pose",     Accept, "read-only" },
    { "assert-groove-aspect",      Accept, "read-only" },
    { "assert-input-meter",        Accept, "read-only" },
    { "assert-live-plan",          Accept, "read-only" },
    { "assert-instrument-slot",    Accept, "read-only" },
    { "assert-lane-overlay",       Accept, "read-only" },
    { "assert-lane-view",          Accept, "read-only" },
    { "assert-meter",              Accept, "read-only; D12's master meter tap" },
    { "assert-midi-events",        Accept, "read-only" },
    { "assert-midi-recorded",      Accept, "read-only" },
    { "assert-plugin-editor-kind", Accept, "read-only" },
    { "assert-plugin-edit-toggle", Accept, "read-only" },
    { "assert-plugin-strip",       Accept, "read-only" },
    { "assert-recorded-clip",      Accept, "read-only" },
    { "assert-system-lane",        Accept, "read-only; it exists FOR system lanes" },
    { "assert-take-lane",          Accept, "read-only" },
    { "assert-track-channels",     Accept, "read-only" },
    { "assert-mixer-layout",       Accept, "read-only" },
    { "assert-mixer-pane",         Accept, "read-only" },
    { "assert-track-detail-layout", Accept, "read-only" },
    // QBX-468 asks it of the master on purpose: what the add row offers
    // there. It opens a browser that is never shown and submits nothing.
    { "track-detail-add-gesture",  Accept, "read-only: opens a browser it never shows, submits nothing" },
    { "assert-ui-fonts",           Accept, "read-only" },
    { "assert-track-detail-sections", Accept, "read-only" },
    { "assert-track-head",         Accept, "read-only" },
    { "assert-button-contrast",    Accept, "read-only" },
    { "assert-track-name",         Accept, "read-only" },
    { "assert-track-volume",       Accept, "read-only" },
    // QBX-341's writer-level seam. It changes no project state; a system
    // lane cannot carry a MIDI-out port (set-track-midi-output refuses one),
    // so the pump refuses it with "the track has no MIDI-out port".
    { "midi-out-emit",             Accept, "a test seam; writes no project state" },

    // ===================== PROPOSAL 45 M7: THE SEND VERBS ==================
    //
    // ROWS THAT THE AUDIT DOES NOT REQUIRE, kept deliberately. These two
    // address a send lane by NAME (`sendName=`) rather than by a lane path, so
    // isLaneAddressed() does not flag them and nothing would fail without a
    // row. They are here because the table's job is to record the DECISION for
    // every verb that can touch a system lane, and a reader auditing that
    // question should not have to notice that these two happen to escape the
    // detector on a technicality.
    //
    // The policy is inverted for them: they EXIST to act on a system lane, and
    // refusing one would refuse the feature.
    { "add-send-lane",    Accept, "M7/AC7.1: it CREATES a system lane" },
    { "remove-send-lane", Accept, "M7: the inverse of the above" },

    // ================== PROPOSAL 47 M0: THE SEND TAP VERBS =================
    //
    // These DO address a lane by path (`track=`), so the detector flags them
    // and a row is required. The source of a send may legitimately BE a system
    // lane -- a send lane feeding another send lane is the shape D6's cycle
    // walk exists to make safe, not one to refuse outright -- so the policy is
    // Conditional rather than Accept or Refuse, and the condition is the
    // routing rather than the role:
    //
    //   * a SEND lane as the source: ACCEPTED, subject to the cycle walk;
    //   * the MASTER lane as the source: REFUSED by role, because the master's
    //     output is the sum that already CONTAINS every send lane, so the edge
    //     that closes the cycle is the mixer's own wiring and is not in the tap
    //     graph the walk can see;
    //   * a lane sending to ITSELF: refused.
    { "add-send",    Conditional,
      "47/D6: a send lane may be a source (cycle-walked); the master may not" },
    { "remove-send", Conditional, "47/D6: as add-send" },
    { "set-send",    Conditional, "47/D6: as add-send" },
    { "assert-sends", Accept, "read-only" },

    // ================= PROPOSAL 55 M2: THE RETURN-TRACK VERBS ===============
    //
    // A return track is a USER track (D1), so a system lane is never the
    // RETURN; the SOURCE may be a send lane (its insert's aux bus is a
    // legitimate source, cycle-walked over the union graph, D7) and never the
    // master, whose output already contains every return. Gate:
    // return_track_refusals.
    { "add-return-track",    Conditional,
      "55/D1+D7: a SEND lane may be the source (cycle-walked); the MASTER is "
      "refused by role; the track it creates is a user track" },
    { "set-return-source",   Conditional,
      "55/D1: the RETURN may not be a system lane (refused); the source as "
      "add-return-track" },
    { "clear-return-source", NotApplicable,
      "a system lane is never a return (set-return-source refuses one), so it "
      "has no source to clear and refuses on that" },
    { "assert-return-track", Accept, "read-only" },
    { "set-capture-gate",    Accept, "a test seam on an asset body, which names no lane" },
    { "assert-capture-hold", Accept, "read-only" },

    // ================== PROPOSAL 55 M4: THE SIDECHAIN VERBS =================
    //
    // A key is a slot attribute, and every lane with a chain has slots: a
    // send lane's or the master lane's insert may be KEYED. The SOURCE may be
    // a send lane (cycle-walked over the union graph, D7) and never the
    // master, whose output already contains every lane, nor the conductor,
    // which carries no audio. Gate: sidechain_refusals.
    { "set-plugin-sidechain",    Conditional,
      "55/D5+D7: any lane with a chain may be KEYED; a SEND lane may be the "
      "source (cycle-walked); the MASTER and the conductor are refused as a "
      "source by role" },
    { "clear-plugin-sidechain",  Accept,
      "55/D5: clears what set-plugin-sidechain may set, on any lane" },
    { "assert-plugin-sidechain", Accept, "read-only" },
    { "assert-path-latency",     Accept, "read-only" },
    { "assert-plugin-latency",   Accept, "read-only" },
    { "plugin-reset-storm",      Accept,
      "a test seam: resets a slot's plugin as an out-of-order page does; any "
      "lane with a chain has slots, the master's included" },
    // Addresses a send lane by NAME (`lane=`), so isLaneAddressed() does not
    // flag it and nothing would fail without a row -- the same technicality
    // add-send-lane escapes on. Present because the table records the DECISION
    // for every verb that can touch a system lane, and this one exists FOR
    // them.
    { "assert-send-inputs", Accept, "read-only; it exists FOR send lanes" },
    // Proposal 47 M5. Both address a lane by path and BOTH accept a system
    // lane, deliberately: a SEND lane has a Sends strip of its own, because a
    // send may feed another send (D6's cycle walk is what makes that safe).
    // The one row a lane's own strip does NOT offer is itself, and that is a
    // property of the strip rather than of the address.
    { "assert-send-strip", Accept, "read-only; a send lane has a strip too" },
    { "send-strip-set",    Accept,
      "47/M5: a send lane may feed another send, so its strip is drivable" },

    // ==================== NOT A DESTINATION OR SUBJECT ====================
    { "remove-sample",  NotApplicable,
      "a REMOVAL. Taking material off a lane must never be refused, or material "
      "that somehow reached one could not be taken away (AC5.1's own reason for "
      "leaving laneAt() alone)" },
    { "remove-asset-placement", NotApplicable, "a REMOVAL, as above" },
    { "export-midi-file", NotApplicable,
      "READS a lane's feed out to a file; a system lane's feed is empty, so the "
      "result is an empty file rather than a policy violation" },
    { "select-track",   NotApplicable,
      "SELECTION, not an edit. A master or conductor lane is hidden by default and has no row "
      "unless the user asked for one; selecting the row they asked for is what "
      "they meant" },
    { "click-lane",         NotApplicable, "selection, as above" },
    { "double-click-lane",  NotApplicable, "selection, as above" },
    { "track-detail-section", NotApplicable,
      "toggles a Track Detail SECTION, whose state is one project-wide "
      "property shared by every track; the lane only picks which panel to "
      "click, so a system lane changes nothing about what is written" },
    { "double-click-control", NotApplicable,
      "resets a CONTROL to its default; it addresses the control, and which "
      "controls a master head has is M4's question, not M5's" },
    { "mixer-meter-tick",   NotApplicable,
      "drives ONE meter tick over the pane; it reads pages and pushes into a "
      "widget, and touches no model state at all -- on a system lane or "
      "anywhere else" },
    { "mixer-strip-set",    NotApplicable,
      "drives a strip's VALUE control; the underlying verb is "
      "set-track-volume, whose own row above carries the refusals, and during "
      "an automation pass it submits nothing at all" },
    { "mixer-strip-menu",   NotApplicable,
      "runs one of the strip context menu's TRACK commands; remove-track / "
      "group-track / ungroup-track each carry their own row above, so the "
      "refusals apply through it rather than to it -- and the strip refuses "
      "to OFFER any of them on a system lane, which mixer_pane_polish gates "
      "with expect=false" },
    { "mixer-strip-toggle", NotApplicable,
      "drives a MIXER STRIP's mute / solo / arm / narrow button; each underlying "
      "verb carries its own row above, so the refusals apply through it rather "
      "than to it -- exactly as they do through track-head-toggle. `narrow` "
      "touches no model state at all" },
    { "track-head-toggle",  NotApplicable,
      "drives whichever head buttons exist; each underlying verb carries its own "
      "row above, so the refusals apply through it rather than to it" },
    { "click-monitor-speaker", NotApplicable,
      "drives the head's monitor speaker, which a system lane's head does not "
      "have; the verb it submits, set-monitor-mode, is Refused above" },
    { "pick-arm-menu",  NotApplicable,
      "drives the head's R-button menu, which a system lane's head does not "
      "have (QBX-396); the verbs it submits, set-track-input and "
      "set-monitor-mode, are Refused above" },
    { "assert-monitor-menu", Accept, "read-only" },
    { "drag-track",     NotApplicable,
      "the UI gesture for move-track / reparent-track, both of which are Refused "
      "above; the master lane's head additionally draws no drag grip (D5)" },
    { "group-track",    NotApplicable,
      "EDIT GROUPS are a user-lane concept and the master is in no childLinks() "
      "list any group walk descends. NOT REFUSED and NOT GATED - a decision "
      "recorded rather than a behaviour proved" },
    { "set-edit-group", NotApplicable, "as group-track" },
    { "set-track-midi-routing", NotApplicable,
      "routes a lane's events to its PARENT or its instrument; a system lane has "
      "neither an event feed nor a parent link. NOT REFUSED and NOT GATED" },
    { "media-browser-drag", NotApplicable,
      "produces a path and hands it to add-sample, which is Refused above -- the "
      "media layer's job ends at the path (proposal 38)" },
    // QBX-376: drop-files' `trackPath` aims the arranger drop (a file it hands
    // to add-sample, Refused above) or names the sampler editor's slot (as
    // sampler-editor, Accept above).
    { "drop-files", NotApplicable,
      "an OS drop: on the arranger it hands the file to add-sample, which is "
      "Refused above; on the sampler editor it drives a NassauDigital slot's "
      "editor, which a system lane cannot hold" },
    { "learn-feel-flow",       NotApplicable, "Feel Flow is a per-user-lane analysis (proposal 40)" },
    { "click-feel-flow-panel", NotApplicable, "as learn-feel-flow" },
    { "set-feel-flow-mode",    NotApplicable, "as learn-feel-flow" },
    { "set-feel-flow-metric",  NotApplicable, "as learn-feel-flow" },
    // QBX-356. Its `source` attribute is WHERE THE VAULT'S LOCATION CAME
    // FROM (`none` | `env` | `settings`, compared against SVault::describe()),
    // which only spells like move-track's lane `source`; the verb names no
    // lane and reads no project.
    { "assert-vault",          NotApplicable,
      "read-only; `source` is where the vault location came from, not a lane" },
    // QBX-358. Its `source` is WHERE A PREFERENCE'S VALUE CAME FROM (`vault`
    // | `ini` | `default`, SSettings::sourceOf()); it names no lane.
    { "assert-option",         NotApplicable,
      "read-only; `source` is where a preference's value came from, not a lane" },
};

const LaneRow *laneRowFor(const QString &verb)
{
    for (const LaneRow &r : kLaneRows)
        if (verb == QLatin1String(r.verb)) return &r;
    return nullptr;
}

// TRACK-ADDRESSEDNESS IS MEASURED, NOT DECLARED, and the first version of this
// audit got that wrong in the exact way the audit exists to prevent. It read
// knownAttributes(), which is an OPTIONAL override -- so set-track-solo,
// set-track-mute, remove-track, move-track, reparent-track and insert-plugin,
// the verbs M5 is actually about, all reported "not track-addressed" because
// they never override it. A default-open detector guarding a default-open
// policy is no guard at all.
//
// So the question is put to readXml() instead: hand the verb an element that
// names a lane and see whether it writes that address back out. A verb that
// round-trips `trackPath` READ it, whatever it declares. The verb's own fixture
// is merged in first where one exists, because several verbs reject an element
// missing a required attribute and would otherwise be missed for the wrong
// reason.
bool isLaneAddressed(SActionRegistry &registry, const QString &verb)
{
    const char *fx = fixtureFor(verb);

    for (const char *key : kLaneAddressingAttrs) {
        SAction *a = registry.create(verb);
        if (!a) return false;

        // The fixture is parsed into `doc` ITSELF, which lives to the end of
        // the iteration (QBX-299). It used to be parsed into a document scoped
        // to the `if (fx)` block and cloned out of it, but a QDom node does not
        // keep its owner document alive: the clone kept a raw pointer to the
        // document private that block's end freed, and setAttribute() below
        // then wrote a refcount into the freed chunk. That write is inside
        // libQt6Xml, which ASan does not instrument, so an ASan build passed;
        // a glibc malloc perturb aborted it every time, and the
        // poisoned_heap.action_roundtrip_test ctest variant holds it.
        QDomDocument doc;
        QDomElement elem;
        if (fx && doc.setContent(QString::fromLatin1(fx)))
            elem = doc.documentElement();
        if (elem.isNull()) {
            elem = doc.createElement(verb);
            doc.appendChild(elem);
        }
        // "$master" is a legal lane address in every spelling, and a verb that
        // stores it verbatim writes it back verbatim; one that parses it into
        // an index path writes the same sentinel out through pathToString().
        elem.setAttribute(QLatin1String(key), QStringLiteral("$master"));

        const bool read = a->readXml(elem, a->formatVersion());
        if (read) {
            QDomDocument out;
            QDomElement outElem;
            writeTo(a, out, outElem);
            for (const char *k2 : kLaneAddressingAttrs) {
                if (!outElem.hasAttribute(QLatin1String(k2))) continue;
                if (outElem.attribute(QLatin1String(k2))
                        .contains(QStringLiteral("$master"))) {
                    delete a;
                    return true;
                }
            }
        }
        delete a;
    }
    return false;
}

}  // namespace

// Audit all registered actions for round-trip correctness.
// Exit code: 0 = all pass, 1 = any failure.
// This test's main(): run as `smaragd --unit-test action_roundtrip_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_action_roundtrip_test( int /*argc*/, char ** /*argv*/ )
{
    SActionRegistry &registry = SActionRegistry::instance();
    QStringList names = registry.knownNames();

    std::cout << "Testing " << names.size() << " actions for round-trip correctness...\n";

    QStringList failures;

    // A fixture for a verb nobody registers is a stale fixture: it silently
    // stops testing anything, which is how this file rotted the first time.
    for (const Fixture &f : kFixtures) {
        if (!names.contains(QLatin1String(f.verb))) {
            failures.append(QString("Stale fixture: no registered verb '%1'")
                                .arg(QLatin1String(f.verb)));
        }
    }

    // AC5.6: the system-lane verb table must cover every track-addressed verb,
    // and must name no verb that no longer exists.
    for (const LaneRow &r : kLaneRows) {
        if (!names.contains(QLatin1String(r.verb)))
            failures.append(QString("Stale system-lane row: no registered verb "
                                    "'%1'").arg(QLatin1String(r.verb)));
    }
    for (const QString &name : names) {
        if (!isLaneAddressed(registry, name)) continue;
        if (!laneRowFor(name)) {
            failures.append(
                QString("AC5.6: '%1' addresses a lane and has NO row in "
                        "kLaneRows. Proposal 45 M5's policy is a blacklist, so "
                        "a verb with no row silently ACCEPTS a system lane. Add "
                        "a row saying Refuse (and a qxa case), Accept, or "
                        "NotApplicable with the reason.").arg(name));
        }
    }

    for (const QString &name : names) {
        QString error;
        if (!testActionRoundTrip(name, error)) {
            failures.append(error);
            std::cout << "FAIL: " << name.toStdString() << "\n";
        } else {
            std::cout << "PASS: " << name.toStdString()
                      << (fixtureFor(name) ? "  (fixture)" : "") << "\n";
        }
    }

    std::cout << "\n";

    if (failures.isEmpty()) {
        std::cout << "All " << names.size() << " actions passed round-trip test.\n";
        return 0;
    } else {
        std::cout << failures.size() << " failures:\n\n";
        for (const QString &failure : failures) {
            std::cout << failure.toStdString() << "\n\n";
        }
        return 1;
    }
}

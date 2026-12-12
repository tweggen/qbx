
#ifndef _SPROJECT_H
#define _SPROJECT_H

#include <qobject.h>
#include <qstring.h>
//#include <qptrlist.h>
#include <qhash.h>
#include <qtextstream.h>
#include <QVariant>
#include <QVariantMap>
#include <QList>
#include <QStringList>
#include <QVector>
#include <QPointer>

#include <atomic>
#include <cstdint>
#include <vector>
#include <memory>

#include "tw/core/twfraction.h"
#include "tw/core/twtypes.h"
#include "tw/events/twtempomap.h"
#include "tw/pages/capture_page_pool.h"
#include "app/model/svaultref.h"

class QDomElement;

class SObject;
class SExternFile;
class SLink;
class CaptureRevalidator;

struct SObjectRegistryEntry;

class SProject 
    : public QObject
{
    Q_OBJECT
public:
    SProject();
    virtual ~SProject();

    /**
     * Wire-format version written into <SProject formatVersion='...'>.
     *
     * 1 = every project written before proposal 37 (the attribute is absent
     *     there, so a reader that finds nothing must assume 1).
     * 2 = the loader's prune-and-retry recovery per element kind (D8a): a
     *     document written by this build may rely on a reader that keeps a
     *     container whose child is missing.
     * 3 = TAKE EXTENTS (plan 53 §4.1, invariant 1′): a take covers only the
     *     span its material occupies, carried by the take link's `startTime`
     *     and the take's own duration, plus `duration=` on `<STakeStack>`
     *     when the column is longer than its takes reach.
     *
     *     THE BUMP IS WHAT MAKES AN OLDER BUILD SAY SO. A version-2 reader
     *     parses such a file without complaint and then sets the COLUMN's
     *     length to the ACTIVE take's (its getDuration() answered the active
     *     take, else take 0's) -- so the clip would shrink and grow as the
     *     user clicked between takes, which is wrong in a way nothing on
     *     screen explains. The loader only WARNS on a newer version and reads
     *     anyway, so the bump buys exactly that warning.
     *
     *     It costs nothing for a file with no partial take: every take is at
     *     startTime 0 with the column's length, `duration=` is omitted, and
     *     the document is byte-identical to what version 2 wrote.
     *
     * A reader NEVER refuses a higher version. Refusing would make a project
     * unopenable by the very builds a user is most likely to have, and every
     * element is skippable by name anyway (an unknown element is warned about
     * and dropped); it warns instead, so a load that then looks odd has a
     * printed reason.
     */
    static constexpr int FORMAT_VERSION = 3;

    /** The version this document declared (1 when the attribute was absent). */
    int formatVersion() const { return formatVersion_; }

    const QString &getFileName();

    // Where this project lives on disk (absolute, '/'-separated; empty for an
    // untitled project). Set by SSaveProjectAction / SLoadProjectAction, which
    // are the only two paths in or out of a .qxp.
    //
    // NOT serialized, and deliberately separate from fileName_: this is the
    // ANCHOR external file references are stored relative to (SFilePathRef), so
    // it has to describe where the file is RIGHT NOW, not where it was when the
    // document was written. A path baked into the file would be exactly wrong
    // after the project folder is moved or copied to another machine — the case
    // relative storage exists to survive.
    void setProjectFilePath( const QString &path );
    const QString &projectFilePath() const { return projectFilePath_; }

    // The directory the project file is in (absolute, '/'-separated), or an
    // empty string for an untitled project. Derived from projectFilePath(), so
    // it follows load, save and Save As. Where the render dialog defaults its
    // output to (QBX-144) and where the recorder writes its takes.
    QString projectDir() const;

    SObject *masterRoot() const;
    void setRootComponent( SObject * );

    // PROPOSAL 60 M4 (QBX-409): publish the graph's path latency and alignment
    // for EVERY root (the master and each arrangement), on the main thread --
    // twComponent::publishPathLatency() over each root's component, which
    // re-reads every slot's cached latency, publishes path/align/Lin and stales
    // what a moved value changes. Returns path(master root). The render
    // session runs the same walk over its root when it starts. Since M7
    // (QBX-412) it then emits latencyPublished(), so a capture read ahead
    // by a path that moved is recaptured (D8); and an offline render calls
    // it before the sampler settle (SApplication::startRender), so a
    // capture or a bounce is never read ahead by a path the cache has left.
    std::uint32_t publishLatency();
    // ...coalesced: one publishLatency() on the next turn of the event loop,
    // however many edits ask for it in this one. SObject::invalidateRenderPath
    // (and its range twin) ask, so path is republished whenever the wiring or
    // the material changes (proposal 60 §3.1).
    void requestLatencyPublish();

    SLink *linkToFile( QString & );

    // Base directory for resolving RELATIVE sample paths passed to linkToFile
    // (set by the action-script runner to the .qxa's directory). When set and a
    // relative path exists under it, linkToFile rewrites the path to that
    // absolute location, so scripts find their fixtures regardless of the
    // process working directory. Empty (default) = resolve against the CWD, as
    // before — interactive/GUI use is unaffected.
    void setSampleBaseDir( const QString &dir ) { sampleBaseDir_ = dir; }
    QString sampleBaseDir() const { return sampleBaseDir_; }
    // Factory for creating an extern-file object from a path, registered by
    // the owning slice (SPlainWave) from a static initializer — the model
    // names no concrete types (proposal 14, Phase 5). Returns NULL on load
    // failure (the factory owns cleanup of its partial object).
    typedef SExternFile *(*ExternFileFactory)( SProject *, QString &fileName );
    static void registerExternFileFactory( ExternFileFactory );

    /**
     * EXTENSION-DISPATCHED content factory (proposal 37 §6.1).
     *
     * `registerExternFileFactory` is the sample path: one factory, any
     * extension, and the result is an SExternFile the project caches by
     * absolute path so two clips of one file share it. An event file is not
     * that shape — a `.mid` is IMPORTED and materialised inline (design §3.1),
     * so it is a plain SObject with no file identity to cache and no reload.
     * Hence a second, suffix-keyed registry rather than a widened one.
     *
     * `linkToFile` consults this registry FIRST (lower-cased suffix, no dot),
     * and falls back to the extern-file factory. Registered by the slice that
     * owns the type, from a static initializer, so the model still names no
     * concrete object type.
     */
    typedef SObject *(*ContentFileFactory)( SProject *, QString &fileName );
    static void registerContentFileFactory( const QStringList &suffixes,
                                            ContentFileFactory );
    /** The suffixes any content factory claims (lower case, no dot). */
    static QStringList contentFileSuffixes();

    // Mark project as partial/corrupt so destructor skips risky cleanup
    void markAsPartialLoad();
    bool isPartialLoad() const { return isPartialLoad_; }

    virtual int serialize( QTextStream & );

    /**
     * THE tempo authority (proposal 37 D2). `twTempoMap` stores SMF's own
     * unit — microseconds per quarter note, an integer — and BPM is a DERIVED
     * view of it. There is deliberately no second tempo scalar on the project:
     * a stored `60/bpm` seconds-per-beat and a stored µs/quarter disagree in
     * the tenth microsecond, and that difference lands on a frame boundary in
     * a long project.
     *
     * The map is the ONLY tick<->frame converter; everything positional in the
     * app goes through it (SMidiCut, SLink's beats timebase, the ruler).
     * Written by exactly one verb, `set-tempo`, plus the loader — see
     * setTempoMap().
     */
    const twTempoMap &tempoMap() const { return tempoMap_; }
    double getBPMTempo() const { return tempoMap_.bpm(); }
    int serializeSelfAttributes( QTextStream & );
    int readPreChildrenAttributes( QDomElement &element );

    // Project sample rate (persisted; default 48000 for a fresh project, 44100
    // when loading a pre-sample-rate file). Applied to tw303aEnvironment when
    // the project becomes current.
    int getSRate() const { return sampleRate_; }
    const std::vector<std::uint32_t> &candidateRates() const { return candidateRates_; }

    // Project channel count (persisted as <SProject channels='N'>; default 2
    // for a legacy file without the attribute). Proposal 36 M1, wired B4/B5.
    //
    // THIS IS THE ONE AUTHORITY FOR WIDTH, and it reaches the graph. Every
    // track builds ONE twTrackMix / twPluginChain / twGainStage / twRewire of
    // this width, the master mixer is this wide, a frozen page is this wide,
    // and RenderSession writes a file of this many channels. A track has no bus
    // count of its own — see main/objects/track/CONTRACT.md inv. 9. Monitoring
    // is the ONE exception and it is a device-side reduction, not a second
    // authority: twSpeaker plays ch0/ch1 and drops the rest.
    //
    // (Until B4 this comment read "THIS IS DATA ONLY. Nothing reads it into a
    // bus count... STrack::setNBusses's shrink path is still Q_ASSERT_X(false)".
    // That was M1's DEFINING constraint and the reason its ACs were written the
    // way they were: propagating a width then would have driven an undo of
    // 6 -> 2 into a shrink that Q_ASSERT_X could not even catch, because Qt
    // defines QT_NO_DEBUG in this build and compiles those out — a silent
    // half-wired graph. B4 deleted setNBusses outright, so both the hazard and
    // the constraint are gone.)
    int channels() const { return channels_; }

    // The permitted widths: 1 / 2 / 4 / 6 / 8. Anything else is REFUSED by
    // set-project-channels, and on LOAD falls back to 2 with a warning — a
    // project must never fail to open over a channel count.
    static bool isValidChannelCount( int n );

    // Position factor for time-based coordinates (exact rational arithmetic).
    // Default: 1/sampleRate (positions measured in sample units).
    // Can be overridden at any hierarchy level for stretching/transformation.
    Fraction getPosFactor() const { return posFactor_; }
    void setPosFactor( const Fraction &factor ) { posFactor_ = factor; }

    // Render-related queries
    // Total project duration (the arrangement's content extent, measured from
    // position 0 to the end of the last placed clip). An empty arrangement is
    // 0 — a render of it is a valid, well-formed, zero-frame file, not a fixed
    // slab of silence. The frames variant is the primary one; the seconds
    // variant is what the render extent is expressed in.
    length_t getDurationFrames() const;
    double getDurationSeconds() const;

    // Time selection (locator in/out markers or arrangement selection)
    bool hasTimeSelection() const;
    struct TimeRange {
        double startSeconds;
        double endSeconds;
    };
    TimeRange getTimeSelection() const;
    void setTimeSelection(double startSeconds, double endSeconds);
    void clearTimeSelection();

    // Generic per-project property store (a QVariantMap; serialized as JSON).
    // Named prop/setProp/hasProp rather than property/setProperty to avoid
    // shadowing QObject's meta-property API. Well-known keys + defaults live in
    // sprojectprops.h.
    QVariant prop( const QString &key, const QVariant &defaultValue = QVariant() ) const;
    void setProp( const QString &key, const QVariant &value );
    bool hasProp( const QString &key ) const;
    // Remove a key altogether, so it reads its *Default() helper again
    // (QBX-326: the inverse of an undoable set-property on a key that was
    // never set -- recordMode, autoFadeMs, deviceAtProjectRate are not in
    // defaults() -- must put the project back to "no key", not write the
    // default into the file). Emits propertyChanged( key, QVariant() ): a
    // listener that cares about the VALUE must read prop( key, default ), not
    // the signal's argument. A no-op, with no signal, when the key is absent.
    void removeProp( const QString &key );
    const QVariantMap &properties() const { return properties_; }
    // Put the property map back to what a NEW SProject starts with,
    // SProjectProps::defaults(), dropping every other key (QBX-169). A LOAD
    // calls it before the file's keys are read, because `load-project` loads
    // INTO this object while File -> Open loads into a `new SProject()`;
    // without it, every key the file is silent about kept the previous
    // document's value. Emits NOTHING, as a fresh project does not and as
    // readPreChildrenAttributes's own per-key inserts do not: it is part of
    // the load, and what listens is rebuilt or re-read after it.
    void resetPropertiesToDefaults();

    // --- Live asset registry (proposal 05 feature (b)) -------------------
    // An asset is a named, shared SObject (today: an SCut windowing a container
    // — the root mixer or a folder track) kept as a reusable resource,
    // independent of where it is placed in the arrangement. The registry pins
    // one reference so the asset survives with zero placements; editing the
    // underlying container changes every placement live (the SObject is pulled
    // each buffer). See plan/proposed/05_TRACK_GROUPING_AND_LIVE_ASSETS.md.
    void registerAsset( const QString &name, SObject *body );
    void unregisterAsset( const QString &name );
    SObject *asset( const QString &name ) const;
    bool hasAsset( const QString &name ) const;
    QList<QString> assetNames() const;
    // Reverse lookup: the registered name of an asset BODY, or empty when the
    // object is not a registered asset. A placement links the body itself
    // (SPlaceAssetAction), so this is how a deletion tells "this clip IS the
    // asset" (undo re-places it, keeping identity) from "this clip is a copy
    // that merely windows the same container" (undo rebuilds a cut).
    QString assetNameOf( const SObject *body ) const;
    // Drop every asset name, releasing the registry's pins. Called before a
    // LOAD for clearArrangements()'s reason: SLoadProjectAction loads INTO
    // this SProject, so without it the previous document's names survive and
    // a loaded body whose name is already taken (SCut re-registers itself
    // only under a FREE name) comes back UNNAMED -- measured, QBX-266: a
    // sampler's asset link read back fine but named no asset.
    void clearAssets();

    // --- LOADED ORPHANS (QBX-314, convention orphan-clips-survive-load) ----
    // An ORPHAN is a clip the file describes that nothing in the file places,
    // and through it whatever only that clip windows (a missing-media
    // placeholder, say). The loader's temporary handle links
    // are its only references, so when ~SProjectLoader drops them its count
    // reaches zero and the next turn of the event loop deletes it -- and the
    // next save drops it. The author's rule is that an orphan survives load
    // and save EXACTLY AS WRITTEN, so the project holds one reference to each.
    //
    // WHO PINS: SProjectLoader::createObjects(), once every object, link and
    // deferred resolver exists, for every loaded CLIP (an element registered
    // as SElementKind::Window) whose ONLY reference is still the loader's
    // handle. Nothing else calls pinLoadedOrphan().
    // WHAT RELEASES: clearLoadedOrphans(), which a LOAD calls (it loads INTO
    // this project, so the previous document's orphans must not be inherited),
    // and ~SProject, before its refcount cascade. Placing an orphan does NOT
    // release it -- see model/CONTRACT.md "Loaded orphans" for why.
    // The list is weak (QPointer) only so that a teardown can never removeRef
    // through a dangling pointer; while pinned an orphan's count is >= 1 and
    // nothing deletes it.
    void pinLoadedOrphan( SObject *obj );
    void clearLoadedOrphans();
    // The pinned orphans still alive, in the order they were pinned, which is
    // their order in the file (SProjectLoader::createObjects pins in document
    // order). sunusedclips::list() is the one reader; it sorts and filters.
    QList<SObject *> loadedOrphans() const;
    // THE ONE RELEASE OF SINGLE PINS (QBX-319, `purge-unused-clips`). Drops
    // this project's pin on each of `clips` that it holds, and returns how
    // many it dropped. An object that is not pinned is ignored, so a caller
    // can never removeRef() what the project does not hold. The released
    // clip then dies by the ordinary path (removeRef's queued check) if
    // nothing else holds it. Not undoable: see model/CONTRACT.md "Loaded
    // orphans" for why an undo pin would make the purge undo itself.
    int releaseLoadedOrphans( const QList<SObject *> &clips );

    // --- Arrangement registry (proposal 09 D3) ---------------------------
    // An ARRANGEMENT is a named summing root that is NOT the project's master
    // root: its output reaches the master only through an asset placed over it
    // (D8), so it is heard exactly once and can never be placed inside its own
    // container. Today the object is always an SStdMixer, but the registry is
    // typed to SObject on purpose -- app/model may not depend on the mixer
    // slice, and D2 defers a second root TYPE rather than forbidding one.
    //
    // The pin is the whole point. An arrangement is reachable from no SLink in
    // the master tree, so without a reference held HERE it is a top-level
    // object nothing owns: ~SProjectLoader drops the loader's handle links and
    // the refcount reaches zero (see registerArrangement). That is the same
    // discipline registerAsset() uses, for a stronger reason.
    void registerArrangement( const QString &name, SObject *root );
    void unregisterArrangement( const QString &name );
    SObject *arrangement( const QString &name ) const;
    bool hasArrangement( const QString &name ) const;
    QList<QString> arrangementNames() const;
    // Reverse lookup: the registered name of a ROOT, or empty when the object
    // is not a registered arrangement. This is what the serializer asks (so a
    // master root writes no attribute and every existing file stays
    // byte-unchanged) and what a path descriptor resolves against (D21).
    QString arrangementNameOf( const SObject *root ) const;
    // Drop every arrangement, releasing the registry's pins. Called before a
    // LOAD: SLoadProjectAction loads INTO the existing SProject rather than
    // constructing a fresh one, so without this the arrangements of the
    // project being replaced survive into the one being opened — they would be
    // merged, and (worse for a gate) an assertion about the loaded document
    // would be satisfied by the registry entries of the previous one.
    void clearArrangements();
    const QHash<QString,SObject*> &arrangements() const { return arrangementDict_; }

    // --- THE SOLO SCOPE (QBX-256) ------------------------------------------
    //
    // What the audibility rule is applied ACROSS. The per-user option
    // `mixer/soloScope` decides it and the SHELL pushes it in here
    // (SApplication::setCurrentProject and the SSettings::changed wire),
    // because `app/model` may not read SSettings while `ssolorules.h` — asked
    // from twelve places in five modules — has the project in hand everywhere
    // it is asked.
    //
    // IT IS RUNTIME STATE AND IS NEVER SERIALIZED. A preference that
    // travelled in the project file would make one user's choice everybody's,
    // and as an audible project property it would also have to stay out of
    // SProjectProps::defaults() — where a value is what every project ever
    // saved reads, so all of them re-render. The default lives in
    // SOpt::def(SOpt::SoloScope) and the member below only mirrors it; a
    // project nobody pushed a scope into answers Global, so the headless
    // paths (unit tests, a .qxa that never touches the option) agree with a
    // first-run app rather than with the old per-root behaviour.
    enum class SoloScope {
        Global,       ///< a solo anywhere is in force everywhere (the default)
        Arrangement   ///< the rule stops at the root that holds the soloed lane
    };
    SoloScope soloScope() const { return soloScope_; }
    void setSoloScope( SoloScope s )
    {
        if( s == soloScope_ ) return;
        soloScope_ = s;
        // Every root's wiring pass and every root's page cache depended on the
        // old answer; see notifySoloTopologyChanged() for why nothing else
        // would tell them.
        emit soloTopologyChanged();
    }

    /**
     * A SOLO FLAG MOVED, AND IN Global SCOPE THAT IS EVERY ROOT'S BUSINESS.
     *
     * A root hears its own lanes' soloChanged / subtreeSoloChanged and re-runs
     * its own wiring pass. Nothing told the OTHER roots, and nothing could:
     * an arrangement is reachable from no SLink in the master tree, and
     * SObject::invalidateRenderPath() bumps only the chains that CONTAIN the
     * lane whose flag moved. So in Global scope a solo in one root left every
     * other root wired for the old answer AND serving pages frozen under it —
     * a solo inside an arrangement left the master's own lanes playing, and a
     * solo on a master lane left the arrangement's asset capture valid and
     * stale (the capture's staleness is keyed on the CONTENT root's content
     * epoch, which no walk from the master ever reaches).
     *
     * Called by the root that saw the change, after its own local pass. In
     * Arrangement scope nothing calls it: the other roots' answers genuinely
     * did not change, and bumping their chains would be invalidation nobody
     * asked for.
     */
    void notifySoloTopologyChanged() { emit soloTopologyChanged(); }

    /**
     * A SOLO FLAG MOVED, IN ANY ROOT, UNDER EITHER SCOPE (QBX-257).
     *
     * This is NOT a second spelling of notifySoloTopologyChanged(), and the
     * difference is the whole reason it exists. That one answers "whose
     * AUDIBILITY must be recomputed", which in Arrangement scope is nobody
     * else's business — so it is deliberately not emitted there, and a
     * consumer that only has to SAY something about solo would hear nothing
     * in that scope at all.
     *
     * This one answers "has the set of soloed lanes changed", which is true
     * in both scopes and is what the status bar's indicator is about. It
     * invalidates nothing and re-wires nothing; the only consumers are
     * readers.
     *
     * The SCOPE changing also changes what such a reader says, and that
     * arrives as soloTopologyChanged() (setSoloScope emits it). A reader
     * therefore connects to BOTH, which is honest: one signal means the set
     * moved, the other that the rule applied to it did.
     */
    void notifySoloSetChanged() { emit soloSetChanged(); }

    /**
     * A MUTE FLAG MOVED on a user lane, in any root (QBX-311).
     *
     * Mute is a property of the mixer CHANNEL (STrack::onTrackMuteChanged),
     * enforced by whichever parent sums the lane -- SStdMixer for a root
     * child, the folder STrack for a nested one -- and each of those raises
     * this after its own pass. Nobody else's audibility changes on a mute,
     * so there is no topology half to it. Readers only, like
     * notifySoloSetChanged(): the one consumer is the live plan, whose
     * frozen-input membership asks ssolo::isLaneAudible, which reads
     * isMuted().
     */
    void notifyMuteSetChanged() { emit muteSetChanged(); }

    // Fire arrangementChanged(). Called from the action chokepoint after every
    // applied action so cached renders (asset captures) invalidate transparently
    // on any edit. Coarse by design (every action, not just arrangement edits);
    // over-invalidation only costs a re-render, never correctness.
    void notifyArrangementChanged() { emit arrangementChanged(); }

    // Fire loaded(). Called by SLoadProjectAction once a load has SUCCEEDED
    // and invalidation is back on (QBX-316). See the signal.
    void notifyLoaded() { emit loaded(); }

    // Fire captureRevalidated(). Invoked (queued) from revalidator worker
    // threads when an async recompute lands, so views repaint and pick up the
    // fresh preview. Deliberately NOT arrangementChanged: that one also drops
    // caches, which would re-schedule the very revalidation that completed.
    Q_INVOKABLE void notifyCaptureRevalidated() { emit captureRevalidated(); }

    // Async capture revalidation (Phase 4).
    // Access to pool and revalidator for SCut integration.
    CaptureRevalidator* getRevalidator() { return revalidator_.get(); }
    CapturePagePool* getPagePool() { return pagePool_.get(); }

    // Proposal 19 Phase 2b: quiesce background revalidation for an exclusive
    // offline render (the render owns the graph; "offline renders stay exact").
    // pauseRevalidation() blocks until in-flight worker jobs drain. Wrappers so
    // app/shell need not include tw/schedule (layering). No-op if no revalidator.
    void pauseRevalidation();
    void resumeRevalidation();

    // Quiesce the worker pool PERMANENTLY, and join it. ~SProject calls this
    // before it touches the object graph: the pool's revalidation lane holds
    // BORROWED pointers into that graph, so a cascade that runs while the
    // workers are live hands them dangling ones. There is no resume.
    void shutdownRevalidation();

    // Suppress capture invalidation during project loading.
    // During deserialization, all pages are empty anyway, so there's no point
    // in triggering invalidation chains. Wrap entire load sequence in:
    //   project->disableInvalidation();
    //   // ... load from XML ...
    //   project->enableInvalidation();  // Triggers full revalidation of all cuts
    // All setters work normally; invalidation is simply deferred until load completes.
    void disableInvalidation() { invalidationSuppressed_++; }
    void enableInvalidation();  // Triggers revalidation pass for loaded cuts
    bool isInvalidationSuppressed() const { return invalidationSuppressed_ > 0; }

    // Read-only access to the loaded extern files / assets, so views (e.g. the
    // extern-file list) can back-fill their rows for a project that was already
    // populated during load — before they connected to the add/remove signals.
    const QHash<QString,SExternFile*> &externFiles() const { return externFileDict_; }
    const QHash<QString,SObject*> &assets() const { return assetDict_; }

    // ---- THE CAPTURE FILES THIS DOCUMENT'S RECORDER WROTE (QBX-315) ------
    //
    // PATHS, NOT OBJECTS. The Unused recordings scan (srecfiles::scanUnused)
    // must list an undone take's WAV whatever became of its model objects: a
    // DeferredDelete that frees the extern file must not take the recording
    // off the list (convention unused-recordings-independent-of-lifetime). The
    // project's own directory covers a SAVED project, but an untitled one has
    // no directory and records elsewhere (Documents, or a test run's output
    // dir), so the recorder notes here every file it starts writing and the
    // scan reads the DISK for them.
    //
    // Session-only, never saved: a reopened project's captures are found
    // through its directory. A load drops the list with the arrangements, for
    // clearArrangements()'s reason -- it belongs to the document being closed.
    void noteCaptureFile( const QString &path )
    { if( !path.isEmpty() && !captureFiles_.contains( path ) ) captureFiles_.append( path ); }
    const QStringList &captureFiles() const { return captureFiles_; }
    void forgetCaptureFiles() { captureFiles_.clear(); }

    // ---- A LOAD'S MISSING EXTERNAL FILES -------------------------------
    //
    // A sample that will not load must NOT take the arrangement down with it.
    // The loader keeps a MISSING PLACEHOLDER for it (SPlainWave::isMissing),
    // so every clip on that sample survives the load with its position, window
    // and duration intact and re-links by itself once the file is back; the
    // paths that could not be found land here.
    //
    // WHY THE PATHS ARE COLLECTED RATHER THAN REPORTED WHERE THEY ARE FOUND:
    // the old behaviour was one anonymous modal "Unable to load file." per
    // miss, raised from deep inside SPlainWave::setWave. On a project carrying
    // three unreachable samples that is three dialogs, none of which names a
    // file — so the one thing the user needs (WHICH file, and where it was
    // looked for) was the one thing not said. While isLoading() is set,
    // setWave records instead of raising, and the shell reports the whole set
    // ONCE after the load, by name.
    //
    // Both spellings are kept: `stored` is what the .qxp actually says (the
    // portable form — see sfilepathref.h), `resolved` is the absolute path
    // that was looked for on THIS machine. A user whose project came from
    // another OS needs to see both to understand the miss.
    struct MissingFile {
        QString stored;      // the spelling in the project file
        QString resolved;    // the absolute path searched on this machine
        // What uses it: "clip" (a wave placeholder), or "sampler layer" (a
        // NassauDigital layer's `file:` src, QBX-368).
        QString where = QStringLiteral( "clip" );
    };
    void beginLoad();
    void endLoad();
    bool isLoading() const { return isLoading_; }
    void noteMissingFile( const QString &stored, const QString &resolved,
                          const QString &where = QStringLiteral( "clip" ) );
    const QVector<MissingFile> &missingFiles() const { return missingFiles_; }

    // ---- VAULT REFERENCES THAT DID NOT RESOLVE (plan 59 V2, QBX-359) -----
    //
    // Every vault reference of this document that has no local file here --
    // a clip's (the placeholder) and a sampler layer's -- ONE entry per hash,
    // with why it did not resolve. It is what "Find missing" searches for.
    // Cleared by beginLoad() like missingFiles(); unlike it, a sampler layer
    // can add to it after the load, when its program binds.
    struct MissingVaultRef {
        SVaultRef ref;
        QString   why;
        QString   where;     // "clip" or "sampler layer"
    };
    void noteMissingVaultRef( const SVaultRef &ref, const QString &why,
                              const QString &where );
    const QVector<MissingVaultRef> &missingVaultRefs() const { return missingVaultRefs_; }

    // ---- "FIND MISSING" RE-LINKS LIVE (QBX-368) ------------------------------
    //
    // The vault item `hash` was found (by its bytes) and is no longer missing:
    // its entry leaves missingVaultRefs(), and the clip line the placeholder
    // gave missingFiles() leaves that list too, so a dialog re-reading both
    // lists shows only what is still missing.
    void forgetMissingVaultRef( const QString &hash );
    // Re-link the MISSING placeholder registered under `key` (a vault item's
    // is `vault:<hash>`) to `localPath`, live (SExternFile::relinkMissingTo),
    // and rekey the dictionary as relocateExternFile does. `ref`, when given,
    // replaces the object's vault reference (the hint where it was found in
    // the vault). Not an action and not a modification: what is SAVED does
    // not change (a vault item is saved as its reference either way), exactly
    // as a load that resolves it does not dirty the project. Returns "" when
    // re-linked, else why not.
    QString relinkMissingExternFile( const QString &key, const QString &localPath,
                                     const SVaultRef *ref = nullptr );

    // Re-point an already-loaded extern file at a different path on disk, with
    // the SAME content (a COPY made by "Collect external media"). Rekeys
    // externFileDict_ and tells the object, so the next save serializes the new
    // location. Deliberately does NOT reload: the bytes are identical, so the
    // resident sample data, its content hash and every sidecar keyed on it stay
    // valid. Returns false when `from` is not a known extern file.
    bool relocateExternFile( const QString &from, const QString &to );

    // WHAT KEEPS THIS PROJECT FROM BEING SELF-CONTAINED (plan 59 inv. 7, V3,
    // QBX-360): every reference to media OUTSIDE the project file's own
    // directory tree, one entry per item, sorted. Three kinds:
    //   - an extern file outside the folder: its absolute path. MISSING
    //     placeholders are included: an unreachable file is by definition not
    //     inside the project folder;
    //   - a VAULT reference (a clip's, resolved or a placeholder): `vault:<hash>`,
    //     wherever the vault keeps the file -- a project that references the
    //     vault does not travel as one folder (D3);
    //   - a sampler layer source, from the providers below (objects/sampler:
    //     a `file:` source outside the folder by its absolute path, a `vault:`
    //     source as `vault:<hash>`).
    // A clip and a layer on the same item are ONE entry. Empty for an untitled
    // project (nothing to be outside OF) and for a project whose every sample
    // sits beside it -- which is what makes a project portable as one folder.
    QStringList externalMediaPaths() const;

    // Media a slice the model cannot name references outside the extern-file
    // dictionary (a sampler layer's source), in externalMediaPaths()'s
    // spelling: an absolute path outside `projectDir`, or `vault:<hash>`.
    // Registered by the owning slice from a static initializer, as the extern
    // file factory is.
    typedef QStringList (*ExternalSourceProvider)( const SProject &, const QString &projectDir );
    static void registerExternalSourceProvider( ExternalSourceProvider );

    // A SERIALIZATION REWRITE (plan 59 §3.8, export; QBX-360). While one is
    // set, the objects that write media references write them as it says
    // instead of as they are: an extern file listed in `files` as the
    // project-relative spelling of its target against `anchor` (and no
    // <vaultref>), a sampler layer whose src is a key of `srcs` with the
    // mapped src. Everything else is written as usual. It changes nothing in
    // the project: export writes a bundle with it set, then clears it. Not
    // owned; the caller keeps it alive while it is set.
    struct MediaRewrite {
        QString anchor;                                  // the .qxp being written
        QHash<const SExternFile *, QString> files;       // -> absolute target
        QHash<QString, QString> srcs;                    // sampler src -> src
    };
    void setMediaRewrite( const MediaRewrite *r ) { mediaRewrite_ = r; }
    const MediaRewrite *mediaRewrite() const { return mediaRewrite_; }

signals:
    void fileNameChanged( const QString & );
    void assetAdded( const QString &name, SObject &body );
    void assetRemoved( const QString &name );
    void arrangementRegistered( const QString &name, SObject &root );
    void arrangementUnregistered( const QString &name );
    // THE DOCUMENT BOUNDARY, announced once (QBX-234). clearArrangements()
    // has exactly one caller -- SLoadProjectAction -- so it IS the moment one
    // document replaces another IN PLACE, and its own comment already states
    // the rule that makes this signal necessary: anything held in a by-name
    // registry rather than in the object tree has to be dropped explicitly or
    // it is inherited by the document being opened (proposal 09 M1).
    //
    // WHY NOT arrangementUnregistered, WHICH FIRES PER NAME. Because the
    // registry it empties is keyed by name and the MASTER root has no name:
    // its key is QString(), it is never registered and so never unregistered,
    // and a project with no arrangements at all unregisters nothing while
    // still crossing the boundary. This fires either way, after the names.
    void arrangementsCleared();
    // A load into THIS project finished and succeeded (QBX-316). A load gives
    // the project a NEW master root while the SProject object stays the same,
    // so a view bound to the previous root has no pointer change to notice:
    // this is its boundary. Raised after the post-load passes and after
    // invalidation resumes, so a listener sees the finished document.
    void loaded();
    // The solo scope changed, or a solo flag moved and the scope is Global:
    // every root re-applies the audibility rule and drops the pages it froze
    // under the old answer (QBX-256, see notifySoloTopologyChanged()).
    void soloTopologyChanged();
    // A solo flag moved, in any root, under EITHER scope — see
    // notifySoloSetChanged(). Readers only; nothing re-wires on this.
    void soloSetChanged();
    // A mute flag moved on a user lane, in any root -- see
    // notifyMuteSetChanged(). Readers only; nothing re-wires on this.
    void muteSetChanged();
    // Any applied action; consumers that cache rendered audio drop their cache.
    void arrangementChanged();
    // Proposal 60 M7 (QBX-412), D8: publishLatency() finished -- every root's
    // path, align and Lin are the values the next render reads. Raised on
    // every publication, moved or not; a consumer that READ a path ahead
    // (an asset capture, SCut::onLatencyPublished) compares its own stamp.
    void latencyPublished();
    // An async capture revalidation landed (preview/metadata fresh); views
    // repaint but nothing invalidates (see notifyCaptureRevalidated()).
    void captureRevalidated();
    void externFileAdded( const SExternFile & );
    void externFileRemoved( const QString );
    void bpmTempoChanged( double );
    void sampleRateChanged( int );
    void channelsChanged( int );
    void propertyChanged( const QString &key, const QVariant &value );

public slots:
    void setFileName( const QString & );
    void addExternObject( const SExternFile & );
    void removeExternObject( QString & );
    /**
     * Write the tempo map. The ONLY writers are `set-tempo` (the verb) and the
     * loader — every other tempo edit is expressed as that action, so an
     * inverse captured in frames is always re-applied at the tempo it was
     * captured under (D2's LIFO undo argument). Emits bpmTempoChanged, which
     * every derived view (the ruler's STimeGridSpec, the transport box,
     * SMidiCut's frame-domain snapshot) already listens to.
     */
    void setTempoMap( const twTempoMap & );
    void setBPMTempo( double );
    void setSRate( int );
    // Refuses an invalid width (see isValidChannelCount) rather than clamping:
    // a silently-adjusted channel count is a project that does not hold what it
    // was told to hold.
    void setChannels( int );
    void setCandidateRates( std::vector<std::uint32_t> );

protected:

private slots:

private:
    std::atomic<bool> latencyPublishPending_{ false };   // see requestLatencyPublish()
    QString fileName_;
    QString projectFilePath_; // see setProjectFilePath()
    QString sampleBaseDir_;   // see setSampleBaseDir()
    SLink *soRoot_;
    twTempoMap tempoMap_;
    int sampleRate_;
    // Declared wire-format version of the document that was loaded; 1 for a
    // file with no formatVersion attribute (see FORMAT_VERSION).
    int formatVersion_ = FORMAT_VERSION;
    int channels_;        // see channels(); 2 for a fresh project
    Fraction posFactor_;  // Time coordinate scaling (default: 1/sampleRate)
    std::vector<std::uint32_t> candidateRates_;
    QVariantMap properties_;

    QHash<QString,SExternFile*> externFileDict_;
    // See missingFiles() / isLoading() above.
    bool isLoading_ = false;
    QVector<MissingFile> missingFiles_;
    QVector<MissingVaultRef> missingVaultRefs_;
    const MediaRewrite *mediaRewrite_ = nullptr;   // see setMediaRewrite()
    QHash<QString,SObject*> assetDict_;
    QHash<QString,SObject*> arrangementDict_;
    // See pinLoadedOrphan(). One reference per entry, taken with addRef().
    QList<QPointer<SObject> > loadedOrphans_;
    // Runtime only, never saved — see the SoloScope block above.
    SoloScope soloScope_ = SoloScope::Global;

    bool isPartialLoad_ = false;  // True if load failed partway through

    // Runtime only, never saved -- see noteCaptureFile().
    QStringList captureFiles_;

    // Invalidation suppression counter (for project loading).
    // When > 0, invalidateAspects() returns early without scheduling revalidation.
    // Incremented by disableInvalidation(), decremented by enableInvalidation().
    // Counter allows nested disable/enable pairs (e.g., subcomponents that also load).
    int invalidationSuppressed_ = 0;

    // Async capture revalidation (Phase 4).
    // Pre-allocated page pool and worker thread pool for non-blocking capture access.
    std::unique_ptr<CapturePagePool> pagePool_;       // 512MB pool (2048 pages)
    std::unique_ptr<CaptureRevalidator> revalidator_;  // 8 worker threads (configurable)
};

#endif

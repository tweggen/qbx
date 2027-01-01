#include "app/testkit/slivetestactions.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include <QCoreApplication>
#include <QDebug>
#include <QDomElement>
#include <QElapsedTimer>
#include <QThread>

#include "app/actions/sactionregistry.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"
#include "app/shell/sapplication.h"
#include "app/shell/slivemonitor.h"
#include "app/testkit/smidiintestactions.h"
#include "app/testkit/stestfilepath.h"
#include "tw/analysis/audio_analysis.h"
#include "tw/devices/audio_input.h"
#include "tw/devices/capture_backend.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/playback/twspeaker.h"
#include "tw/schedule/capture_revalidator.h"

using namespace strackpath;

namespace {

// Resolve a test artifact / fixture the way every other assert verb does.
bool resolveOrReject( const QString &name, const SProject *project,
                      const char *verb, QString &out )
{
    SApplication &app = SApplication::app();
    const QString dir = app.testOutputDir();
    if( dir.isEmpty() ) {
        qWarning() << verb << ": no --test-output-dir; refusing to guess";
        return false;
    }
    out = resolveTestFilePath( name, dir, project );
    return true;
}

}  // namespace

// --- assert-monitor-latency -------------------------------------------------

QStringList SAssertMonitorLatencyAction::knownAttributes() const
{
    return { QStringLiteral( "filename" ),   QStringLiteral( "inputFile" ),
             QStringLiteral( "channel" ),    QStringLiteral( "startFrame" ),
             QStringLiteral( "frameCount" ), QStringLiteral( "maxFrames" ),
             QStringLiteral( "searchFrames" ),
             QStringLiteral( "minCorrelation" ),
             QStringLiteral( "refStartFrame" ), QStringLiteral( "maxDriftFrames" ) };
}

SApplyResult SAssertMonitorLatencyAction::apply( SProject *project )
{
    if( filename_.isEmpty() || inputFile_.isEmpty() ) {
        qWarning() << "assert-monitor-latency: filename and inputFile are both required";
        return { false, nullptr };
    }
    QString capPath, inPath;
    if( !resolveOrReject( filename_, project, "assert-monitor-latency", capPath ) )
        return { false, nullptr };
    if( !resolveOrReject( inputFile_, project, "assert-monitor-latency", inPath ) )
        return { false, nullptr };

    std::string err;
    int capRate = 0, inRate = 0;
    std::vector<float> in;
    // The input side has to cover the window PLUS the search range on both
    // sides: a monitored block is LATER than the input frame it carries, so
    // the match sits earlier in the file, and the whole file is short enough
    // to read outright.
    if( !audio::readAudioRegion( inPath.toStdString(), 0, -1, channel_, in, inRate, err )
        || in.empty() ) {
        qWarning() << "assert-monitor-latency: cannot read input file" << inPath
                   << QString::fromStdString( err );
        return { false, nullptr };
    }

    // ONE measurement, at a window start. Returns false (having said why) when
    // the window cannot be read, is silent, or correlates with nothing.
    auto measure = [&]( qint64 start, qint64 &lagOut, double &corrOut ) -> bool {
        std::vector<float> cap;
        if( !audio::readAudioRegion( capPath.toStdString(), start, frameCount_,
                                     channel_, cap, capRate, err )
            || cap.empty() ) {
            qWarning() << "assert-monitor-latency: cannot read capture window from"
                       << capPath << "at" << start << QString::fromStdString( err );
            return false;
        }
        if( capRate != inRate ) {
            qWarning() << "assert-monitor-latency: rate mismatch, capture" << capRate
                       << "vs input" << inRate
                       << "- the live lane only runs at the project rate";
            return false;
        }

        // NORMALISED cross-correlation. The peak is then a SIMILARITY in
        // [-1, 1] rather than an energy, so `minCorrelation` means the same
        // thing whatever the level is - which matters because a monitored
        // signal has been through a fader and an insert.
        const std::size_t n = cap.size();
        double capEnergy = 0.0;
        for( float v : cap ) capEnergy += (double) v * v;
        if( capEnergy <= 0.0 ) {
            qWarning() << "assert-monitor-latency: the capture window at" << start
                       << "is SILENT - nothing was monitored";
            return false;
        }

        double  bestCorr = -2.0;
        qint64  bestLag  = -1;
        // Lag L means "the capture frame at `start` carries the input frame at
        // (start - L)", i.e. the output is L frames behind the input. The file
        // is LOOPED by FileAudioInput, so the index wraps.
        const qint64 inLen = (qint64) in.size();
        for( qint64 lag = 0; lag <= searchFrames_; ++lag ) {
            qint64 base = ( start - lag ) % inLen;
            if( base < 0 ) base += inLen;
            double dot = 0.0, inEnergy = 0.0;
            for( std::size_t i = 0; i < n; ++i ) {
                const float b = in[(std::size_t) ( ( base + (qint64) i ) % inLen )];
                dot      += (double) cap[i] * b;
                inEnergy += (double) b * b;
            }
            if( inEnergy <= 0.0 ) continue;
            const double corr = dot / std::sqrt( capEnergy * inEnergy );
            if( corr > bestCorr ) { bestCorr = corr; bestLag = lag; }
        }

        if( bestCorr < minCorrelation_ ) {
            qWarning() << "assert-monitor-latency: the capture at" << start
                       << "does not correlate with the input at any lag - best"
                       << bestCorr << "at" << bestLag << "frames, needed" << minCorrelation_;
            return false;
        }
        lagOut  = bestLag;
        corrOut = bestCorr;
        return true;
    };

    qint64 bestLag = -1;
    double bestCorr = 0.0;
    if( !measure( startFrame_, bestLag, bestCorr ) ) return { false, nullptr };
    if( bestLag > maxFrames_ ) {
        qWarning() << "assert-monitor-latency: monitored lag" << bestLag
                   << "frames exceeds the budget" << maxFrames_
                   << "(correlation" << bestCorr << ")";
        return { false, nullptr };
    }

    // QBX-320: the DRIFT against a reference window of the same run. A clock
    // stall that leaves the monitored input permanently late reads here as a
    // drift of the stalled frames; the absolute lag cannot see it, because the
    // device start moves it by more than that from box to box.
    if( refStartFrame_ >= 0 ) {
        qint64 refLag = -1;
        double refCorr = 0.0;
        if( !measure( refStartFrame_, refLag, refCorr ) ) return { false, nullptr };
        const qint64 drift = bestLag - refLag;
        if( maxDriftFrames_ >= 0 && std::llabs( drift ) > maxDriftFrames_ ) {
            qWarning() << "assert-monitor-latency FAILED: the monitored lag DRIFTED by"
                       << drift << "frames - lag" << bestLag << "at" << startFrame_
                       << "against" << refLag << "at" << refStartFrame_
                       << "(correlations" << bestCorr << refCorr << "), budget"
                       << maxDriftFrames_;
            return { false, nullptr };
        }
        qDebug() << "assert-monitor-latency: drift" << drift << "frames - lag"
                 << bestLag << "at" << startFrame_ << "against" << refLag << "at"
                 << refStartFrame_ << "(correlations" << bestCorr << refCorr
                 << "), budget" << maxDriftFrames_;
    }

    qDebug() << "assert-monitor-latency: lag" << bestLag << "frames ("
             << ( 1000.0 * (double) bestLag / (double) ( capRate ? capRate : 48000 ) )
             << "ms ), correlation" << bestCorr << ", budget" << maxFrames_;
    return { true, nullptr };
}

void SAssertMonitorLatencyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "filename", filename_ );
    elem.setAttribute( "inputFile", inputFile_ );
    elem.setAttribute( "maxFrames", QString::number( maxFrames_ ) );
    if( channel_ != 0 )         elem.setAttribute( "channel", QString::number( channel_ ) );
    if( startFrame_ != 24000 )  elem.setAttribute( "startFrame", QString::number( startFrame_ ) );
    if( frameCount_ != 24000 )  elem.setAttribute( "frameCount", QString::number( frameCount_ ) );
    if( searchFrames_ != 24000 )elem.setAttribute( "searchFrames", QString::number( searchFrames_ ) );
    if( minCorrelation_ != 0.5 )
        elem.setAttribute( "minCorrelation", QString::number( minCorrelation_ ) );
    if( refStartFrame_ >= 0 )
        elem.setAttribute( "refStartFrame", QString::number( refStartFrame_ ) );
    if( maxDriftFrames_ >= 0 )
        elem.setAttribute( "maxDriftFrames", QString::number( maxDriftFrames_ ) );
}

bool SAssertMonitorLatencyAction::readXml( const QDomElement &elem, int )
{
    filename_       = elem.attribute( "filename", "" );
    inputFile_      = elem.attribute( "inputFile", "" );
    channel_        = elem.attribute( "channel", "0" ).toInt();
    startFrame_     = elem.attribute( "startFrame", "24000" ).toLongLong();
    frameCount_     = elem.attribute( "frameCount", "24000" ).toLongLong();
    maxFrames_      = elem.attribute( "maxFrames", "8192" ).toLongLong();
    searchFrames_   = elem.attribute( "searchFrames", "24000" ).toLongLong();
    minCorrelation_ = elem.attribute( "minCorrelation", "0.5" ).toDouble();
    refStartFrame_  = elem.attribute( "refStartFrame", "-1" ).toLongLong();
    maxDriftFrames_ = elem.attribute( "maxDriftFrames", "-1" ).toLongLong();
    return true;
}

// --- assert-frozen-lane (QBX-320) -------------------------------------------

QStringList SAssertFrozenLaneAction::knownAttributes() const
{
    return { QStringLiteral( "minStallFrames" ),     QStringLiteral( "maxStallFrames" ),
             QStringLiteral( "minDiscardedMissFrames" ),
             QStringLiteral( "maxDiscardedMissFrames" ),
             QStringLiteral( "minWarmReroots" ),     QStringLiteral( "maxColdReroots" ),
             QStringLiteral( "minResyncFrames" ),    QStringLiteral( "maxResyncFrames" ),
             QStringLiteral( "minCatchUps" ),
             QStringLiteral( "minCatchUpResyncFrames" ),
             QStringLiteral( "maxCatchUpResyncFrames" ),
             QStringLiteral( "minForcedLateCatchUpFrames" ),
             QStringLiteral( "minRerootHandoffs" ),
             QStringLiteral( "minSupersededRootDemands" ),
             QStringLiteral( "maxInputDiscardExcessFrames" ),
             QStringLiteral( "minEarlyChases" ),
             QStringLiteral( "minChaseMisses" ), QStringLiteral( "maxChaseMisses" ),
             QStringLiteral( "maxChaseMissFrames" ),
             QStringLiteral( "minExcusedCatchUps" ), QStringLiteral( "maxPumpRepositions" ),
             QStringLiteral( "minPreRollTracks" ),
             QStringLiteral( "minJoins" ), QStringLiteral( "maxJoinLate" ),
             QStringLiteral( "minRechases" ), QStringLiteral( "maxRechaseGapFrames" ),
             QStringLiteral( "minTailDeferrals" ),
             QStringLiteral( "maxJoinCancels" ), QStringLiteral( "minJoinGrows" ),
             QStringLiteral( "minJoinArrivalMoves" ), QStringLiteral( "minJoinNewChildren" ),
             QStringLiteral( "minAlignGrows" ), QStringLiteral( "maxAlignHoles" ),
             QStringLiteral( "minJoinHandIns" ), QStringLiteral( "minJoinTakeOvers" ),
             QStringLiteral( "maxJoinClaimLagSteps" ) };
}

SApplyResult SAssertFrozenLaneAction::apply( SProject * )
{
    SApplication &app = SApplication::app();
    std::shared_ptr<twSpeaker> spk = app.getSpeaker();
    if( !spk ) {
        qWarning() << "assert-frozen-lane: no speaker";
        return { false, nullptr };
    }
    const qint64 stall  = (qint64) spk->frozenStallFrames();
    const qint64 disc   = (qint64) spk->frozenDiscardedMissFrames();
    const qint64 warm   = (qint64) spk->warmReroots();
    const qint64 cold   = (qint64) spk->coldReroots();
    SLiveMonitor *lm    = app.liveMonitor();
    const qint64 resync = lm ? (qint64) lm->pumpResyncFrames() : 0;
    const qint64 cups   = lm ? (qint64) lm->pumpCatchUps() : 0;
    const qint64 cuRes  = lm ? (qint64) lm->pumpCatchUpResyncFrames() : 0;
    const qint64 forced = lm ? (qint64) lm->pumpForcedLateCatchUpFrames() : 0;
    const qint64 hand   = (qint64) audio::AudioEngine::rerootHandoffsAdopted();
    const qint64 supd   = (qint64) audio::AudioEngine::supersededRootDemands();
    // QBX-401: what the DEVICE lost to resync discards, against what the pump
    // says it paid. A resync that reaches a shared input once per armed track
    // shows as a positive excess.
    const qint64 inDisc = lm ? (qint64) lm->inputDiscardedFrames() : 0;
    const qint64 excess = inDisc - ( resync + cuRes );
    const qint64 early  = lm ? (qint64) lm->pumpEarlyChases() : 0;     // QBX-443
    const qint64 cmiss  = lm ? (qint64) lm->pumpChaseMisses() : 0;
    const qint64 cmissF = lm ? (qint64) lm->pumpChaseMissFrames() : 0;
    const qint64 excCu  = lm ? (qint64) lm->pumpExcusedCatchUps() : 0;   // QBX-453
    const qint64 reps   = lm ? (qint64) lm->pumpRepositions() : 0;
    const qint64 busyX  = (qint64) audio::AudioEngine::busyCrossingsServed();   // QBX-464
    const qint64 preT   = lm ? (qint64) lm->pumpPreRollTracks() : 0;   // QBX-442
    const qint64 joins  = lm ? (qint64) lm->pumpJoins() : 0;           // QBX-460
    const qint64 jBack  = lm ? (qint64) lm->pumpJoinHandBacks() : 0;
    const qint64 jLate  = lm ? (qint64) lm->pumpJoinLate() : 0;
    const qint64 jCanc  = lm ? (qint64) lm->pumpJoinCancels() : 0;
    const qint64 rch    = lm ? (qint64) lm->pumpRechases() : 0;          // QBX-482
    const qint64 rchOut = lm ? (qint64) lm->pumpRechaseFadeOuts() : 0;
    const qint64 rchIn  = lm ? (qint64) lm->pumpRechaseFadeIns() : 0;
    const qint64 rchGap = lm ? (qint64) lm->pumpRechaseGapFrames() : 0;
    const qint64 tDefer = lm ? (qint64) lm->pumpTailDeferrals() : 0;     // QBX-486
    const qint64 jGrow  = lm ? (qint64) lm->pumpJoinGrows() : 0;         // QBX-490
    const qint64 jReop  = lm ? (qint64) lm->pumpJoinReopens() : 0;
    const qint64 jDrop  = lm ? (qint64) lm->pumpJoinDrops() : 0;
    const qint64 jArr   = lm ? (qint64) lm->pumpJoinArrivalMoves() : 0;
    const qint64 jKids  = lm ? (qint64) lm->pumpJoinNewChildren() : 0;
    const qint64 aGrow  = lm ? (qint64) lm->pumpAlignGrows() : 0;       // QBX-493
    const qint64 aHole  = lm ? (qint64) lm->pumpAlignHoles() : 0;
    const qint64 jIn    = lm ? (qint64) lm->pumpJoinHandIns() : 0;      // QBX-501
    const qint64 jComb  = lm ? (qint64) lm->pumpJoinCombines() : 0;
    const qint64 jTake  = lm ? (qint64) lm->pumpJoinTakeOvers() : 0;
    const qint64 jLag   = lm ? (qint64) lm->pumpJoinMaxClaimLagSteps() : 0;
    // Fields APPENDED (QBX-323, QBX-325, QBX-336), never inserted: assertions
    // match substrings.
    const QString desc = QStringLiteral( "stallFrames=%1 discardedMissFrames=%2 "
                                         "warmReroots=%3 coldReroots=%4 resyncFrames=%5 "
                                         "catchUps=%6 catchUpResyncFrames=%7 "
                                         "forcedLateCatchUpFrames=%8 rerootHandoffs=%9" )
                             .arg( stall ).arg( disc ).arg( warm ).arg( cold ).arg( resync )
                             .arg( cups ).arg( cuRes ).arg( forced ).arg( hand )
                         + QStringLiteral( " supersededRootDemands=%1" ).arg( supd )
                         + QStringLiteral( " inputDiscardFrames=%1 inputDiscardExcessFrames=%2" )
                               .arg( inDisc ).arg( excess )
                         // APPENDED (QBX-443, shell inv. 102).
                         + QStringLiteral( " earlyChases=%1 chaseMisses=%2 chaseMissFrames=%3" )
                               .arg( early ).arg( cmiss ).arg( cmissF )
                         // APPENDED (QBX-453).
                         + QStringLiteral( " excusedCatchUps=%1 pumpRepositions=%2" )
                               .arg( excCu ).arg( reps )
                         // APPENDED (QBX-464, playback inv. 23).
                         + QStringLiteral( " busyCrossingsServed=%1" ).arg( busyX )
                         // APPENDED (QBX-442, playback inv. 24).
                         + QStringLiteral( " preRollTracks=%1" ).arg( preT )
                         // APPENDED (QBX-460, playback inv. 29).
                         + QStringLiteral( " joins=%1 joinHandBacks=%2 joinLate=%3 joinCancels=%4" )
                               .arg( joins ).arg( jBack ).arg( jLate ).arg( jCanc )
                         // APPENDED (QBX-482, playback inv. 33).
                         + QStringLiteral( " rechases=%1 rechaseFadeOuts=%2 rechaseFadeIns=%3 "
                                           "rechaseGapFrames=%4" )
                               .arg( rch ).arg( rchOut ).arg( rchIn ).arg( rchGap )
                         // APPENDED (QBX-486, playback inv. 35).
                         + QStringLiteral( " tailDeferrals=%1" ).arg( tDefer )
                         // APPENDED (QBX-490, playback inv. 36 (b) as amended).
                         + QStringLiteral( " joinGrows=%1 joinReopens=%2 joinDrops=%3" )
                               .arg( jGrow ).arg( jReop ).arg( jDrop )
                         // APPENDED (QBX-492, playback inv. 29 as amended).
                         + QStringLiteral( " joinArrivalMoves=%1 joinNewChildren=%2" )
                               .arg( jArr ).arg( jKids )
                         // APPENDED (QBX-493, shell inv. 98 item 4 as amended).
                         + QStringLiteral( " alignGrows=%1 alignHoles=%2" )
                               .arg( aGrow ).arg( aHole )
                         // APPENDED (QBX-501, playback inv. 29 as amended).
                         + QStringLiteral( " joinHandIns=%1 joinCombines=%2 joinTakeOvers=%3 "
                                           "joinMaxClaimLagSteps=%4" )
                               .arg( jIn ).arg( jComb ).arg( jTake ).arg( jLag );
    bool ok = true;
    auto check = [&]( const char *what, qint64 v, qint64 lo, qint64 hi ) {
        if( lo >= 0 && v < lo ) {
            qWarning() << "assert-frozen-lane FAILED:" << what << v << "below" << lo << "-" << desc;
            ok = false;
        }
        if( hi >= 0 && v > hi ) {
            qWarning() << "assert-frozen-lane FAILED:" << what << v << "above" << hi << "-" << desc;
            ok = false;
        }
    };
    check( "stallFrames", stall, minStall_, maxStall_ );
    check( "discardedMissFrames", disc, minDiscarded_, maxDiscarded_ );
    check( "warmReroots", warm, minWarm_, -1 );
    check( "coldReroots", cold, -1, maxCold_ );
    check( "resyncFrames", resync, minResync_, maxResync_ );
    check( "catchUps", cups, minCatchUps_, -1 );
    check( "catchUpResyncFrames", cuRes, minCatchUpResync_, maxCatchUpResync_ );
    check( "forcedLateCatchUpFrames", forced, minForcedLate_, -1 );
    check( "rerootHandoffs", hand, minHandoffs_, -1 );
    check( "supersededRootDemands", supd, minSuperseded_, -1 );
    check( "inputDiscardExcessFrames", excess, -1, maxInputDiscardExcess_ );
    check( "earlyChases", early, minEarlyChases_, -1 );
    check( "chaseMisses", cmiss, minChaseMisses_, maxChaseMisses_ );
    check( "chaseMissFrames", cmissF, -1, maxChaseMissFrames_ );
    check( "excusedCatchUps", excCu, minExcusedCatchUps_, -1 );
    check( "pumpRepositions", reps, -1, maxPumpRepositions_ );
    check( "preRollTracks", preT, minPreRollTracks_, -1 );
    check( "joins", joins, minJoins_, -1 );
    check( "joinLate", jLate, -1, maxJoinLate_ );
    check( "rechases", rch, minRechases_, -1 );
    check( "rechaseGapFrames", rchGap, -1, maxRechaseGapFrames_ );
    check( "tailDeferrals", tDefer, minTailDeferrals_, -1 );
    check( "joinCancels", jCanc, -1, maxJoinCancels_ );
    check( "joinGrows", jGrow, minJoinGrows_, -1 );
    check( "joinArrivalMoves", jArr, minJoinArrivalMoves_, -1 );
    check( "joinNewChildren", jKids, minJoinNewChildren_, -1 );
    check( "alignGrows", aGrow, minAlignGrows_, -1 );
    check( "alignHoles", aHole, -1, maxAlignHoles_ );
    check( "joinHandIns", jIn, minJoinHandIns_, -1 );
    check( "joinTakeOvers", jTake, minJoinTakeOvers_, -1 );
    check( "joinMaxClaimLagSteps", jLag, -1, maxJoinClaimLagSteps_ );
    if( !ok ) return { false, nullptr };
    qDebug() << "assert-frozen-lane: OK -" << desc;
    return { true, nullptr };
}

void SAssertFrozenLaneAction::writeXml( QDomElement &elem ) const
{
    auto put = [&]( const char *k, qint64 v ) {
        if( v >= 0 ) elem.setAttribute( k, QString::number( v ) );
    };
    put( "minStallFrames", minStall_ );        put( "maxStallFrames", maxStall_ );
    put( "minDiscardedMissFrames", minDiscarded_ );
    put( "maxDiscardedMissFrames", maxDiscarded_ );
    put( "minWarmReroots", minWarm_ );         put( "maxColdReroots", maxCold_ );
    put( "minResyncFrames", minResync_ );      put( "maxResyncFrames", maxResync_ );
    put( "minCatchUps", minCatchUps_ );
    put( "minCatchUpResyncFrames", minCatchUpResync_ );
    put( "maxCatchUpResyncFrames", maxCatchUpResync_ );
    put( "minForcedLateCatchUpFrames", minForcedLate_ );
    put( "minRerootHandoffs", minHandoffs_ );
    put( "minSupersededRootDemands", minSuperseded_ );
    put( "maxInputDiscardExcessFrames", maxInputDiscardExcess_ );
    put( "minEarlyChases", minEarlyChases_ );
    put( "minChaseMisses", minChaseMisses_ );
    put( "maxChaseMisses", maxChaseMisses_ );
    put( "maxChaseMissFrames", maxChaseMissFrames_ );
    put( "minExcusedCatchUps", minExcusedCatchUps_ );
    put( "maxPumpRepositions", maxPumpRepositions_ );
    put( "minPreRollTracks", minPreRollTracks_ );
    put( "minJoins", minJoins_ );
    put( "maxJoinLate", maxJoinLate_ );
    put( "minRechases", minRechases_ );
    put( "maxRechaseGapFrames", maxRechaseGapFrames_ );
    put( "minTailDeferrals", minTailDeferrals_ );
    put( "maxJoinCancels", maxJoinCancels_ );
    put( "minJoinGrows", minJoinGrows_ );
    put( "minJoinArrivalMoves", minJoinArrivalMoves_ );
    put( "minJoinNewChildren", minJoinNewChildren_ );
    put( "minAlignGrows", minAlignGrows_ );
    put( "maxAlignHoles", maxAlignHoles_ );
    put( "minJoinHandIns", minJoinHandIns_ );
    put( "minJoinTakeOvers", minJoinTakeOvers_ );
    put( "maxJoinClaimLagSteps", maxJoinClaimLagSteps_ );
}

bool SAssertFrozenLaneAction::readXml( const QDomElement &elem, int )
{
    auto get = [&]( const char *k ) { return elem.attribute( k, "-1" ).toLongLong(); };
    minStall_     = get( "minStallFrames" );
    maxStall_     = get( "maxStallFrames" );
    minDiscarded_ = get( "minDiscardedMissFrames" );
    maxDiscarded_ = get( "maxDiscardedMissFrames" );
    minWarm_      = get( "minWarmReroots" );
    maxCold_      = get( "maxColdReroots" );
    minResync_    = get( "minResyncFrames" );
    maxResync_    = get( "maxResyncFrames" );
    minCatchUps_      = get( "minCatchUps" );
    minCatchUpResync_ = get( "minCatchUpResyncFrames" );
    maxCatchUpResync_ = get( "maxCatchUpResyncFrames" );
    minForcedLate_    = get( "minForcedLateCatchUpFrames" );
    minHandoffs_      = get( "minRerootHandoffs" );
    minSuperseded_    = get( "minSupersededRootDemands" );
    maxInputDiscardExcess_ = get( "maxInputDiscardExcessFrames" );
    minEarlyChases_     = get( "minEarlyChases" );
    minChaseMisses_     = get( "minChaseMisses" );
    maxChaseMisses_     = get( "maxChaseMisses" );
    maxChaseMissFrames_ = get( "maxChaseMissFrames" );
    minExcusedCatchUps_ = get( "minExcusedCatchUps" );
    maxPumpRepositions_ = get( "maxPumpRepositions" );
    minPreRollTracks_   = get( "minPreRollTracks" );
    minJoins_           = get( "minJoins" );
    maxJoinLate_        = get( "maxJoinLate" );
    minRechases_         = get( "minRechases" );
    maxRechaseGapFrames_ = get( "maxRechaseGapFrames" );
    minTailDeferrals_    = get( "minTailDeferrals" );
    maxJoinCancels_      = get( "maxJoinCancels" );
    minJoinGrows_        = get( "minJoinGrows" );
    minJoinArrivalMoves_ = get( "minJoinArrivalMoves" );
    minJoinNewChildren_  = get( "minJoinNewChildren" );
    minAlignGrows_       = get( "minAlignGrows" );
    maxAlignHoles_       = get( "maxAlignHoles" );
    minJoinHandIns_      = get( "minJoinHandIns" );
    minJoinTakeOvers_    = get( "minJoinTakeOvers" );
    maxJoinClaimLagSteps_ = get( "maxJoinClaimLagSteps" );
    return true;
}

// --- inject-pump-late (QBX-323 test seam) -----------------------------------

QStringList SInjectPumpLateAction::knownAttributes() const
{
    return { QStringLiteral( "frames" ) };
}

SApplyResult SInjectPumpLateAction::apply( SProject * )
{
    SLiveMonitor *lm = SApplication::app().liveMonitor();
    if( !lm || !lm->forcePumpLateForTest( frames_ ) ) {
        qWarning() << "inject-pump-late: no live pump";
        return { false, nullptr };
    }
    qWarning() << "inject-pump-late: TEST FAULT - the live pump idles until the clock"
               << "has passed its position by" << frames_ << "frame(s)";
    return { true, nullptr };
}

void SInjectPumpLateAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "frames", QString::number( frames_ ) );
}

bool SInjectPumpLateAction::readXml( const QDomElement &elem, int )
{
    bool ok = false;
    frames_ = elem.attribute( "frames", "1024" ).toLongLong( &ok );
    return ok && frames_ > 0;
}

// --- inject-seek-late (QBX-545 test seam) -----------------------------------

QStringList SInjectSeekLateAction::knownAttributes() const
{
    return { QStringLiteral( "ms" ) };
}

SApplyResult SInjectSeekLateAction::apply( SProject * )
{
    SLiveMonitor *lm = SApplication::app().liveMonitor();
    if( !lm || !lm->deferPumpSeekForTest( ms_ ) ) {
        qWarning() << "inject-seek-late: no live pump";
        return { false, nullptr };
    }
    qWarning() << "inject-seek-late: TEST FAULT - the live pump is descheduled for" << ms_
               << "ms at the next seek";
    return { true, nullptr };
}

void SInjectSeekLateAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "ms", QString::number( ms_ ) );
}

bool SInjectSeekLateAction::readXml( const QDomElement &elem, int )
{
    bool ok = false;
    ms_ = elem.attribute( "ms", "60" ).toInt( &ok );
    return ok && ms_ > 0;
}

// --- set-live-tail-cap (QBX-454 test seam) -----------------------------------

QStringList SSetLiveTailCapAction::knownAttributes() const
{
    return { QStringLiteral( "frames" ) };
}

SApplyResult SSetLiveTailCapAction::apply( SProject * )
{
    SLiveMonitor::setTailCapForTest( frames_ );
    qWarning() << "set-live-tail-cap: TEST FAULT - hand-back tails built from now on cap their"
                  " pre-rendered buffer at" << frames_ << "frames (0 = the 4 s tail cap)";
    return { true, nullptr };
}

void SSetLiveTailCapAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "frames", QString::number( frames_ ) );
}

bool SSetLiveTailCapAction::readXml( const QDomElement &elem, int )
{
    bool ok = false;
    frames_ = elem.attribute( "frames", "0" ).toLongLong( &ok );
    return ok && frames_ >= 0;
}

// --- set-live-tail-pace (QBX-481 test seam) ----------------------------------

QStringList SSetLiveTailPaceAction::knownAttributes() const
{
    return { QStringLiteral( "speed" ) };
}

SApplyResult SSetLiveTailPaceAction::apply( SProject * )
{
    SLiveMonitor::setTailPaceForTest( speed_ );
    qWarning() << "set-live-tail-pace: TEST FAULT - the tail worker renders hand-back tails no"
                  " faster than" << speed_ << "x realtime (0 = its own speed)";
    return { true, nullptr };
}

void SSetLiveTailPaceAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "speed", QString::number( speed_ ) );
}

bool SSetLiveTailPaceAction::readXml( const QDomElement &elem, int )
{
    bool ok = false;
    speed_ = elem.attribute( "speed", "0" ).toDouble( &ok );
    return ok && speed_ >= 0.0;
}

// --- wait-live-handback (QBX-485 test seam) ----------------------------------

QStringList SWaitLiveHandbackAction::knownAttributes() const
{
    return { QStringLiteral( "stage" ), QStringLiteral( "timeoutMs" ) };
}

SApplyResult SWaitLiveHandbackAction::apply( SProject * )
{
    SLiveMonitor *mon = SApplication::app().liveMonitor();
    if( !mon ) {
        qWarning() << "wait-live-handback: no live monitor";
        return { false, nullptr };
    }
    QElapsedTimer timer;
    timer.start();
    while( mon->tailStageForTest() != stage_ ) {
        if( timer.elapsed() > timeoutMs_ ) {
            qWarning() << "wait-live-handback: TIMEOUT after" << timeoutMs_ << "ms; the tail's"
                          " stage is" << mon->tailStageForTest() << "not" << stage_;
            return { false, nullptr };
        }
        QCoreApplication::processEvents( QEventLoop::AllEvents, 1 );
        QThread::usleep( 200 );
    }
    qDebug().noquote() << QStringLiteral( "wait-live-handback: stage %1 after %2 ms" )
                              .arg( stage_ ).arg( timer.elapsed() );
    return { true, nullptr };
}

void SWaitLiveHandbackAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "stage", stage_ == 0 ? "none" : stage_ == 1 ? "prerender" : "handback" );
    elem.setAttribute( "timeoutMs", timeoutMs_ );
}

bool SWaitLiveHandbackAction::readXml( const QDomElement &elem, int )
{
    const QString st = elem.attribute( "stage", "handback" );
    if( st == "none" ) stage_ = 0;
    else if( st == "prerender" ) stage_ = 1;
    else if( st == "handback" ) stage_ = 2;
    else return false;
    bool ok = false;
    timeoutMs_ = elem.attribute( "timeoutMs", "5000" ).toInt( &ok );
    return ok && timeoutMs_ > 0;
}

// --- inject-late-pages (QBX-527 test seam) -----------------------------------

QStringList SInjectLatePagesAction::knownAttributes() const
{
    return { QStringLiteral( "ms" ) };
}

SApplyResult SInjectLatePagesAction::apply( SProject * )
{
    SLiveMonitor::delayFrozenPagesForTest( ms_ );
    qWarning() << "inject-late-pages: TEST FAULT - every page the freeze path starts in the next"
               << ms_ << "ms lands at that window's end";
    return { true, nullptr };
}

void SInjectLatePagesAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "ms", QString::number( ms_ ) );
}

bool SInjectLatePagesAction::readXml( const QDomElement &elem, int )
{
    bool ok = false;
    ms_ = elem.attribute( "ms", "0" ).toInt( &ok );
    return ok && ms_ >= 0;
}

// --- inject-slow-chase (QBX-443 test seam) -----------------------------------

QStringList SInjectSlowChaseAction::knownAttributes() const
{
    return { QStringLiteral( "ms" ), QStringLiteral( "count" ) };
}

SApplyResult SInjectSlowChaseAction::apply( SProject * )
{
    SLiveMonitor::delayLiveChasesForTest( ms_, count_ );
    qWarning() << "inject-slow-chase: TEST FAULT - the next" << count_
               << "live instrument chase(s) on the pump thread sleep" << ms_ << "ms first";
    return { true, nullptr };
}

void SInjectSlowChaseAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "ms", QString::number( ms_ ) );
    if( count_ != 1 ) elem.setAttribute( "count", QString::number( count_ ) );
}

bool SInjectSlowChaseAction::readXml( const QDomElement &elem, int )
{
    bool ok = false;
    ms_    = elem.attribute( "ms", "0" ).toInt( &ok );
    count_ = elem.attribute( "count", "1" ).toInt();
    return ok && ms_ >= 0 && count_ >= 0;
}

// --- inject-frozen-miss (QBX-320 test seam) ---------------------------------

QStringList SInjectFrozenMissAction::knownAttributes() const
{
    return { QStringLiteral( "blocks" ) };
}

SApplyResult SInjectFrozenMissAction::apply( SProject * )
{
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    if( !spk ) {
        qWarning() << "inject-frozen-miss: no speaker";
        return { false, nullptr };
    }
    spk->forceFrozenMissesForTest( blocks_ );
    qWarning() << "inject-frozen-miss: TEST FAULT - the next" << blocks_
               << "frozen-lane pull(s) will be skipped as misses";
    return { true, nullptr };
}

void SInjectFrozenMissAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "blocks", QString::number( blocks_ ) );
}

bool SInjectFrozenMissAction::readXml( const QDomElement &elem, int )
{
    bool ok = false;
    blocks_ = elem.attribute( "blocks", "1" ).toInt( &ok );
    return ok && blocks_ >= 0;
}

// --- set-arm-interleave (QBX-451 test seam) --------------------------------

QStringList SSetArmInterleaveAction::knownAttributes() const
{
    return { QStringLiteral( "trackPath" ), QStringLiteral( "position" ),
             QStringLiteral( "mode" ), QStringLiteral( "expect" ) };
}

SApplyResult SSetArmInterleaveAction::apply( SProject *project )
{
    SLiveMonitor *lm = SApplication::app().liveMonitor();
    if( !lm ) {
        qWarning() << "set-arm-interleave: no live monitor";
        return { false, nullptr };
    }
    if( expectFired_ ) {
        int fired = 0;
        const QString report = lm->armInterleaveReportForTest( &fired );
        if( fired < 1 || !report.contains( QStringLiteral( " completed=1 " ) ) ) {
            qWarning() << "set-arm-interleave FAILED: no armed interleave fired and completed"
                       << "since the last expect - no arm reached the window -" << report;
            return { false, nullptr };
        }
        // QBX-477: a retry hold's witness is that the node's retry really met
        // the retired dep - otherwise the window was not reached and a pass
        // would prove nothing.
        if( report.contains( QStringLiteral( " retry=1 " ) )
            && ( report.contains( QStringLiteral( " skips=0" ) )
                 || report.contains( QStringLiteral( " skips=-1" ) ) ) ) {
            qWarning() << "set-arm-interleave FAILED: the held node's retry kept no retired dep"
                       << "(schedule inv. 17) -" << report;
            return { false, nullptr };
        }
        qDebug() << "set-arm-interleave: OK -" << report;
        return { true, nullptr };
    }
    STrack *track = nullptr;
    if( project ) {
        SObject *mixer = splacements::rootNamed( project, pathRoot_ );
        track = dynamic_cast<STrack *>( splacements::laneAt( mixer, trackPath_ ) );
    }
    if( !track ) {
        qWarning() << "set-arm-interleave: no track at" << qualifiedToString( pathRoot_, trackPath_ );
        return { false, nullptr };
    }
    if( !lm->setArmInterleaveForTest( track, position_, mode_ ) ) {
        qWarning() << "set-arm-interleave: refused (no revalidator or root, already armed, "
                      "or mode retry found no node to hold)";
        return { false, nullptr };
    }
    qWarning() << "set-arm-interleave: TEST FAULT armed - the root page at" << position_
               << ( mode_ == SLiveMonitor::ArmInterleaveReplan
                        ? "is demanded right after the next arm's drain"
                        : mode_ == SLiveMonitor::ArmInterleaveRetry
                              ? "has a node held before its verify-at-publish"
                              : "was demanded before the next arm's drain" )
               << "and runs once that arm owns its processors";
    return { true, nullptr };
}

void SSetArmInterleaveAction::writeXml( QDomElement &elem ) const
{
    if( expectFired_ ) {
        elem.setAttribute( "expect", "fired" );
        return;
    }
    elem.setAttribute( "trackPath", qualifiedToString( pathRoot_, trackPath_ ) );
    elem.setAttribute( "position", QString::number( position_ ) );
    elem.setAttribute( "mode", mode_ == SLiveMonitor::ArmInterleaveReplan  ? "replan"
                             : mode_ == SLiveMonitor::ArmInterleaveRetry ? "retry"
                                                                         : "dependent" );
}

bool SSetArmInterleaveAction::readXml( const QDomElement &elem, int )
{
    expectFired_ = elem.attribute( "expect" ) == QLatin1String( "fired" );
    if( expectFired_ ) return true;
    trackPath_ = parseInto( pathRoot_, elem.attribute( "trackPath" ) );
    bool ok = false;
    position_ = elem.attribute( "position", "393216" ).toLongLong( &ok );
    const QString mode = elem.attribute( "mode", "dependent" );
    if( mode == QLatin1String( "dependent" ) )   mode_ = SLiveMonitor::ArmInterleaveDependent;
    else if( mode == QLatin1String( "replan" ) ) mode_ = SLiveMonitor::ArmInterleaveReplan;
    else if( mode == QLatin1String( "retry" ) )  mode_ = SLiveMonitor::ArmInterleaveRetry;
    else return false;
    return ok && position_ >= 0;
}

// --- set-reroot-cache-hold (QBX-325 test seam) ------------------------------

QStringList SSetRerootCacheHoldAction::knownAttributes() const
{
    return { QStringLiteral( "ms" ), QStringLiteral( "at" ) };
}

SApplyResult SSetRerootCacheHoldAction::apply( SProject * )
{
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    if( !spk ) {
        qWarning() << "set-reroot-cache-hold: no speaker";
        return { false, nullptr };
    }
    spk->setRerootCacheHoldForTest( ms_, atProbe_ );
    qWarning() << "set-reroot-cache-hold: TEST FAULT - the next re-root below the master"
               << "finds the new root's page cache locked for" << ms_ << "ms from"
               << ( atProbe_ ? "its warm/cold probe" : "its publication" );
    return { true, nullptr };
}

void SSetRerootCacheHoldAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "ms", QString::number( ms_ ) );
    elem.setAttribute( "at", atProbe_ ? "probe" : "publish" );
}

bool SSetRerootCacheHoldAction::readXml( const QDomElement &elem, int )
{
    bool ok = false;
    ms_ = elem.attribute( "ms", "100" ).toInt( &ok );
    const QString at = elem.attribute( "at", "publish" );
    if( at != "publish" && at != "probe" ) return false;
    atProbe_ = ( at == "probe" );
    return ok && ms_ > 0;
}

// --- set-reroot-master-edit (QBX-333 test seam) ------------------------------

// How many armed edits have run (main thread: the seam fires inside
// twSpeaker::setLiveMasterClosure, which SLiveMonitor calls there).
static int s_rerootMasterEditsFired = 0;

QStringList SSetRerootMasterEditAction::knownAttributes() const
{
    return { QStringLiteral( "expect" ) };
}

SApplyResult SSetRerootMasterEditAction::apply( SProject * )
{
    if( expectFired_ ) {
        if( s_rerootMasterEditsFired < 1 ) {
            qWarning() << "set-reroot-master-edit FAILED: the armed master lane edit"
                       << "never ran - no re-root below the master reached its gap";
            return { false, nullptr };
        }
        qDebug() << "set-reroot-master-edit: OK - the edit ran"
                 << s_rerootMasterEditsFired << "time(s)";
        return { true, nullptr };
    }
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    if( !spk ) {
        qWarning() << "set-reroot-master-edit: no speaker";
        return { false, nullptr };
    }
    // Resolved when it FIRES, not here: the case arms the seam before the
    // insert that makes the master a Closure.
    spk->setRerootGapEditForTest( [] {
        SProject *p = SApplication::app().getCurrentProject();
        // The master root on purpose: a re-root below the master happens only
        // on the master mixer, the one wired to the device.
        SStdMixer *m = dynamic_cast<SStdMixer *>( splacements::rootNamed( p, QString() ) );
        STrack *lane = m ? m->masterLane() : nullptr;
        if( !lane ) {
            qWarning() << "set-reroot-master-edit: no master lane to edit";
            return;
        }
        qWarning() << "set-reroot-master-edit: TEST FAULT - the master lane is edited"
                   << "between the re-root's probe and its publication";
        ++s_rerootMasterEditsFired;
        lane->invalidateRenderPath();
    } );
    qWarning() << "set-reroot-master-edit: TEST FAULT armed - the next re-root below the"
               << "master is followed by an edit on the master lane before it is published";
    return { true, nullptr };
}

void SSetRerootMasterEditAction::writeXml( QDomElement &elem ) const
{
    if( expectFired_ ) elem.setAttribute( "expect", "fired" );
}

bool SSetRerootMasterEditAction::readXml( const QDomElement &elem, int )
{
    const QString e = elem.attribute( "expect", "" );
    if( !e.isEmpty() && e != QLatin1String( "fired" ) ) return false;
    expectFired_ = !e.isEmpty();
    return true;
}

// --- set-reroot-stale (QBX-320 test seam) -----------------------------------

QStringList SSetRerootStaleAction::knownAttributes() const
{
    return { QStringLiteral( "stale" ) };
}

SApplyResult SSetRerootStaleAction::apply( SProject * )
{
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    if( !spk ) {
        qWarning() << "set-reroot-stale: no speaker";
        return { false, nullptr };
    }
    spk->setStaleRerootForTest( stale_ );
    qWarning() << "set-reroot-stale: TEST FAULT -" << ( stale_ ? "the next" : "no" )
               << "re-root below the master will find the new root's pages stale";
    return { true, nullptr };
}

void SSetRerootStaleAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "stale", stale_ ? "1" : "0" );
}

bool SSetRerootStaleAction::readXml( const QDomElement &elem, int )
{
    stale_ = elem.attribute( "stale", "1" ) != QLatin1String( "0" );
    return true;
}

// --- set-readahead-hold (QBX-336 test seam) ---------------------------------

QStringList SSetReadaheadHoldAction::knownAttributes() const
{
    return { QStringLiteral( "hold" ) };
}

SApplyResult SSetReadaheadHoldAction::apply( SProject * )
{
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    if( !spk ) {
        qWarning() << "set-readahead-hold: no speaker";
        return { false, nullptr };
    }
    if( hold_ ) {
        if( !spk->holdReadaheadPassForTest( 2000 ) ) {
            qWarning() << "set-readahead-hold: the readahead did not park within 2 s"
                          " (is the transport rolling?)";
            spk->releaseReadaheadPassForTest();
            return { false, nullptr };
        }
        qWarning() << "set-readahead-hold: TEST FAULT - the readahead is parked with"
                      " its copy of the frozen root";
        return { true, nullptr };
    }
    if( !spk->releaseReadaheadPassForTest() ) {
        qWarning() << "set-readahead-hold: nothing was parked";
        return { false, nullptr };
    }
    qWarning() << "set-readahead-hold: released - the parked pass goes on with the root it copied";
    return { true, nullptr };
}

void SSetReadaheadHoldAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "hold", hold_ ? "1" : "0" );
}

bool SSetReadaheadHoldAction::readXml( const QDomElement &elem, int )
{
    hold_ = elem.attribute( "hold", "1" ) != QLatin1String( "0" );
    return true;
}

// --- assert-audio-continuity ------------------------------------------------

QStringList SAssertAudioContinuityAction::knownAttributes() const
{
    return { QStringLiteral( "filename" ),   QStringLiteral( "channel" ),
             QStringLiteral( "startFrame" ), QStringLiteral( "frameCount" ),
             QStringLiteral( "maxGapFrames" ), QStringLiteral( "maxStep" ),
             QStringLiteral( "silenceLevel" ), QStringLiteral( "frequency" ),
             QStringLiteral( "maxResidual" ), QStringLiteral( "chaseMissGaps" ),
             QStringLiteral( "envelopeWindow" ), QStringLiteral( "minEnvelope" ),
             QStringLiteral( "maxEnvelope" ) };
}

SApplyResult SAssertAudioContinuityAction::apply( SProject *project )
{
    if( filename_.isEmpty() ) {
        qWarning() << "assert-audio-continuity: no filename given";
        return { false, nullptr };
    }
    if( maxResidual_ >= 0.0 && !( frequency_ > 0.0 ) ) {
        qWarning() << "assert-audio-continuity: maxResidual needs a frequency (Hz)";
        return { false, nullptr };
    }
    if( envelopeWindow_ != 0 &&
        ( !( frequency_ > 0.0 ) || envelopeWindow_ < 16 ||
          ( minEnvelope_ < 0.0 && maxEnvelope_ < 0.0 ) ) ) {
        qWarning() << "assert-audio-continuity: envelopeWindow needs a frequency (Hz), "
                      "at least 16 frames and a minEnvelope or maxEnvelope";
        return { false, nullptr };
    }
    if( envelopeWindow_ == 0 && ( minEnvelope_ >= 0.0 || maxEnvelope_ >= 0.0 ) ) {
        qWarning() << "assert-audio-continuity: minEnvelope/maxEnvelope need an envelopeWindow";
        return { false, nullptr };
    }
    QString path;
    if( !resolveOrReject( filename_, project, "assert-audio-continuity", path ) )
        return { false, nullptr };

    std::string err;
    int rate = 0;
    std::vector<float> x;
    if( !audio::readAudioRegion( path.toStdString(), startFrame_, frameCount_,
                                 channel_, x, rate, err ) ) {
        qWarning() << "assert-audio-continuity: cannot read" << path
                   << QString::fromStdString( err );
        return { false, nullptr };
    }
    if( x.empty() ) {
        qWarning() << "assert-audio-continuity: the region is EMPTY";
        return { false, nullptr };
    }

    qint64 gap = 0, worstGap = 0, worstGapAt = -1;
    double worstStep = 0.0;
    qint64 worstStepAt = -1;
    // QBX-443: every run longer than maxGapFrames, for chaseMissGaps.
    QList<QPair<qint64, qint64> > longGaps;   // (start, length)
    auto closeGap = [&]( qint64 endIdx ) {
        if( maxGapFrames_ >= 0 && gap > maxGapFrames_ )
            longGaps.append( qMakePair( startFrame_ + endIdx - gap, gap ) );
    };
    for( std::size_t i = 0; i < x.size(); ++i ) {
        const double a = std::fabs( (double) x[i] );
        if( a < silenceLevel_ ) {
            ++gap;
            if( gap > worstGap ) { worstGap = gap; worstGapAt = startFrame_ + (qint64) i - gap + 1; }
        } else {
            closeGap( (qint64) i );
            gap = 0;
        }
        if( i > 0 ) {
            const double step = std::fabs( (double) x[i] - (double) x[i - 1] );
            if( step > worstStep ) { worstStep = step; worstStepAt = startFrame_ + (qint64) i; }
        }
    }

    // QBX-439: THE SINE PREDICTOR. x[n] = 2cos(w)x[n-1] - x[n-2] holds exactly
    // for any sine of frequency w, whatever its phase and amplitude, so the
    // residual is zero on a steady note and non-zero exactly where the
    // waveform is not that sine's continuation.
    double  worstRes   = 0.0;
    qint64  worstResAt = -1;
    if( maxResidual_ >= 0.0 && rate > 0 ) {
        const double c = 2.0 * std::cos( 2.0 * 3.14159265358979323846 * frequency_ / (double) rate );
        for( std::size_t i = 2; i < x.size(); ++i ) {
            const double r = std::fabs( (double) x[i] - c * (double) x[i - 1] + (double) x[i - 2] );
            if( r > worstRes ) { worstRes = r; worstResAt = startFrame_ + (qint64) i; }
        }
    }

    // QBX-522: THE ENVELOPE FIT. The predictor above is blind to a slow
    // level change (QBX-517: a dip over a 2.5 ms fade keeps every residual
    // small), so each window's AMPLITUDE is fitted too: least squares on
    // sin/cos at `frequency`, phase-free, sqrt(a^2 + b^2). A dropped copy, a
    // doubled one, a fade with nothing under it and a level step all move it.
    double envLo = 1e30, envHi = -1.0;
    qint64 envLoAt = -1, envHiAt = -1;
    if( envelopeWindow_ > 0 && rate > 0 ) {
        const double w = 2.0 * 3.14159265358979323846 * frequency_ / (double) rate;
        const std::size_t W = (std::size_t) envelopeWindow_;
        for( std::size_t s0 = 0; s0 + W <= x.size(); s0 += W ) {
            double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0;
            for( std::size_t i = s0; i < s0 + W; ++i ) {
                const double t  = w * (double) ( startFrame_ + (qint64) i );
                const double sn = std::sin( t ), cs = std::cos( t ), v = (double) x[i];
                ss += sn * sn; cc += cs * cs; sc += sn * cs; xs += v * sn; xc += v * cs;
            }
            const double det = ss * cc - sc * sc;
            if( std::fabs( det ) < 1e-12 ) continue;
            const double a = ( xs * cc - xc * sc ) / det;
            const double b = ( xc * ss - xs * sc ) / det;
            const double amp = std::sqrt( a * a + b * b );
            const qint64 at  = startFrame_ + (qint64) s0;
            if( amp < envLo ) { envLo = amp; envLoAt = at; }
            if( amp > envHi ) { envHi = amp; envHiAt = at; }
        }
    }

    bool ok = true;
    if( envelopeWindow_ > 0 && minEnvelope_ >= 0.0 && envLo < minEnvelope_ ) {
        qWarning() << "assert-audio-continuity: lowest fitted amplitude" << envLo
                   << "in the" << envelopeWindow_ << "frame window at" << envLoAt
                   << "(" << frequency_ << "Hz ) is below" << minEnvelope_;
        ok = false;
    }
    if( envelopeWindow_ > 0 && maxEnvelope_ >= 0.0 && envHi > maxEnvelope_ ) {
        qWarning() << "assert-audio-continuity: highest fitted amplitude" << envHi
                   << "in the" << envelopeWindow_ << "frame window at" << envHiAt
                   << "(" << frequency_ << "Hz ) is above" << maxEnvelope_;
        ok = false;
    }
    if( maxResidual_ >= 0.0 && worstRes > maxResidual_ ) {
        qWarning() << "assert-audio-continuity: largest sine-predictor residual" << worstRes
                   << "at" << worstResAt << "(" << frequency_ << "Hz ) exceeds" << maxResidual_;
        ok = false;
    }
    closeGap( (qint64) x.size() );
    if( chaseMissGaps_ && maxGapFrames_ >= 0 ) {
        // QBX-443 (shell inv. 102): a long run is a COUNTED chase miss or a
        // failure. The pump's account is the bound: no more runs than misses,
        // and no more silence than the frames it says the RT went without.
        SLiveMonitor *lm = SApplication::app().liveMonitor();
        const qint64 misses = lm ? (qint64) lm->pumpChaseMisses() : 0;
        const qint64 frames = lm ? (qint64) lm->pumpChaseMissFrames() : 0;
        qint64 total = 0;
        QStringList runs;
        for( const QPair<qint64, qint64> &g : longGaps ) {
            total += g.second;
            runs << QStringLiteral( "%1@%2" ).arg( g.second ).arg( g.first );
        }
        const qint64 allowed = frames + (qint64) longGaps.size() * maxGapFrames_;
        const QString acct = QStringLiteral( "runs over %1: %2 [%3], %4 frames; pump "
                                             "chaseMisses=%5 chaseMissFrames=%6" )
                                 .arg( maxGapFrames_ ).arg( longGaps.size() )
                                 .arg( runs.join( ' ' ) ).arg( total )
                                 .arg( misses ).arg( frames );
        if( (qint64) longGaps.size() > misses || total > allowed ) {
            qWarning() << "assert-audio-continuity: silent runs the pump did NOT count as"
                          " chase misses -" << acct;
            ok = false;
        } else {
            qDebug() << "assert-audio-continuity: chase-miss account -" << acct;
        }
    } else if( maxGapFrames_ >= 0 && worstGap > maxGapFrames_ ) {
        qWarning() << "assert-audio-continuity: longest silent run" << worstGap
                   << "frames at" << worstGapAt << "exceeds" << maxGapFrames_;
        ok = false;
    }
    if( maxStep_ >= 0.0 && worstStep > maxStep_ ) {
        qWarning() << "assert-audio-continuity: largest sample step" << worstStep
                   << "at" << worstStepAt << "exceeds" << maxStep_;
        ok = false;
    }
    if( !ok ) return { false, nullptr };
    qDebug() << "assert-audio-continuity: longest gap" << worstGap
             << "frames, largest step" << worstStep << "over" << (qint64) x.size()
             << "frames from" << startFrame_;
    if( maxResidual_ >= 0.0 )
        qDebug() << "assert-audio-continuity: largest sine-predictor residual" << worstRes
                 << "at" << worstResAt;
    if( envelopeWindow_ > 0 )
        qDebug() << "assert-audio-continuity: fitted amplitude" << envLo << "at" << envLoAt
                 << "to" << envHi << "at" << envHiAt << "(" << envelopeWindow_ << "frame windows )";
    return { true, nullptr };
}

void SAssertAudioContinuityAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "filename", filename_ );
    if( channel_ != 0 )        elem.setAttribute( "channel", QString::number( channel_ ) );
    if( startFrame_ != 0 )     elem.setAttribute( "startFrame", QString::number( startFrame_ ) );
    if( frameCount_ != -1 )    elem.setAttribute( "frameCount", QString::number( frameCount_ ) );
    if( maxGapFrames_ >= 0 )   elem.setAttribute( "maxGapFrames", QString::number( maxGapFrames_ ) );
    if( maxStep_ >= 0.0 )      elem.setAttribute( "maxStep", QString::number( maxStep_ ) );
    if( silenceLevel_ != 0.001 )
        elem.setAttribute( "silenceLevel", QString::number( silenceLevel_ ) );
    if( frequency_ > 0.0 )     elem.setAttribute( "frequency", QString::number( frequency_, 'g', 10 ) );
    if( maxResidual_ >= 0.0 )  elem.setAttribute( "maxResidual", QString::number( maxResidual_ ) );
    if( chaseMissGaps_ )       elem.setAttribute( "chaseMissGaps", "1" );
    if( envelopeWindow_ != 0 ) elem.setAttribute( "envelopeWindow", QString::number( envelopeWindow_ ) );
    if( minEnvelope_ >= 0.0 )  elem.setAttribute( "minEnvelope", QString::number( minEnvelope_, 'g', 10 ) );
    if( maxEnvelope_ >= 0.0 )  elem.setAttribute( "maxEnvelope", QString::number( maxEnvelope_, 'g', 10 ) );
}

bool SAssertAudioContinuityAction::readXml( const QDomElement &elem, int )
{
    filename_     = elem.attribute( "filename", "" );
    channel_      = elem.attribute( "channel", "0" ).toInt();
    startFrame_   = elem.attribute( "startFrame", "0" ).toLongLong();
    frameCount_   = elem.attribute( "frameCount", "-1" ).toLongLong();
    maxGapFrames_ = elem.attribute( "maxGapFrames", "-1" ).toLongLong();
    maxStep_      = elem.attribute( "maxStep", "-1" ).toDouble();
    silenceLevel_ = elem.attribute( "silenceLevel", "0.001" ).toDouble();
    frequency_    = elem.attribute( "frequency", "0" ).toDouble();
    maxResidual_  = elem.attribute( "maxResidual", "-1" ).toDouble();
    chaseMissGaps_ = elem.attribute( "chaseMissGaps", "0" ).toInt() != 0;
    envelopeWindow_ = elem.attribute( "envelopeWindow", "0" ).toLongLong();
    minEnvelope_    = elem.attribute( "minEnvelope", "-1" ).toDouble();
    maxEnvelope_    = elem.attribute( "maxEnvelope", "-1" ).toDouble();
    return true;
}

// --- assert-render-policy ---------------------------------------------------

QStringList SAssertRenderPolicyAction::knownAttributes() const
{
    return { QStringLiteral( "liveThreadRefusals" ),
             QStringLiteral( "liveOwnedRefusals" ),
             QStringLiteral( "minLiveOwnedRefusals" ),
             QStringLiteral( "maxNodeRetries" ),
             QStringLiteral( "maxMissPages" ),
             QStringLiteral( "maxDepthDrops" ),
             QStringLiteral( "minPlanDepth" ),
             QStringLiteral( "liveReleasedRenders" ),
             QStringLiteral( "minTailPlayedFrames" ),
             QStringLiteral( "tailRunOuts" ),
             QStringLiteral( "minTailRunOuts" ) };
}

SApplyResult SAssertRenderPolicyAction::apply( SProject *project )
{
    const qint64 liveThread = (qint64) twRtThreadGuard::liveThreadRefusals();
    const qint64 liveOwned  = (qint64) SLiveMonitor::liveOwnedRefusals();

    bool ok = true;
    if( maxNodeRetries_ >= 0 || maxMissPages_ >= 0 || maxDepthDrops_ >= 0
        || minPlanDepth_ >= 0 ) {
        CaptureRevalidator *sched = project ? project->getRevalidator() : nullptr;
        if( !sched ) {
            qWarning() << "assert-render-policy: maxNodeRetries/maxMissPages asked,"
                          " but the project has no scheduler";
            return { false, nullptr };
        }
        const CaptureRevalidator::GraphStats st = sched->graphStats();
        qDebug() << "assert-render-policy: scheduler nodesExecuted" << st.nodesExecuted
                 << "nodeRetries" << st.nodeRetries << "missPages" << st.missPages
                 << "selfStale" << st.selfStale << "depthDrops" << st.depthDrops
                 << "maxDepth" << st.maxDepth;
        if( maxDepthDrops_ >= 0 && (qint64) st.depthDrops > maxDepthDrops_ ) {
            qWarning() << "assert-render-policy: depthDrops" << (qint64) st.depthDrops
                       << "exceeds" << maxDepthDrops_
                       << "- the planner's depth guard left dependencies unplanned"
                       << "(deepest expansion" << (qint64) st.maxDepth << ")";
            ok = false;
        }
        if( minPlanDepth_ >= 0 && (qint64) st.maxDepth < minPlanDepth_ ) {
            qWarning() << "assert-render-policy: maxDepth" << (qint64) st.maxDepth
                       << "is below the required minimum" << minPlanDepth_
                       << "- the case is not as deep as it claims";
            ok = false;
        }
        if( maxNodeRetries_ >= 0 && (qint64) st.nodeRetries > maxNodeRetries_ ) {
            qWarning() << "assert-render-policy: nodeRetries" << (qint64) st.nodeRetries
                       << "exceeds" << maxNodeRetries_
                       << "- verify-at-publish re-rendered pages";
            ok = false;
        }
        if( maxMissPages_ >= 0 && (qint64) st.missPages > maxMissPages_ ) {
            qWarning() << "assert-render-policy: missPages" << (qint64) st.missPages
                       << "exceeds" << maxMissPages_
                       << "- a render read a page its plan did not declare";
            ok = false;
        }
    }
    if( liveThread > maxLiveThreadRefusals_ ) {
        qWarning() << "assert-render-policy: liveThreadRefusals" << liveThread
                   << "exceeds" << maxLiveThreadRefusals_
                   << "- the pump reached freezePage";
        ok = false;
    }
    if( liveOwned > maxLiveOwnedRefusals_ ) {
        qWarning() << "assert-render-policy: liveOwnedRefusals" << liveOwned
                   << "exceeds" << maxLiveOwnedRefusals_
                   << "- a freeze arrived at a live-owned processor";
        ok = false;
    }
    if( liveOwned < minLiveOwnedRefusals_ ) {
        qWarning() << "assert-render-policy: liveOwnedRefusals" << liveOwned
                   << "is below the required minimum" << minLiveOwnedRefusals_
                   << "- the ownership guard never fired, so this case proved"
                      " nothing about it";
        ok = false;
    }
    // QBX-454 (plugins inv. 71, playback inv. 22): the hand-back's READER.
    // liveReleasedRenders - a live thread (the pump, its tail worker)
    // rendering a processor that is not live-owned: the old tail did that on
    // every block between the freeze path's pages. minTailPlayedFrames - the
    // pump played the worker's pre-rendered buffer at all (a tail that never
    // reached the ring passes a level window by luck of the page's timing).
    const qint64 released = (qint64) SLiveMonitor::liveReleasedRenders();
    const qint64 played   = (qint64) SLiveMonitor::tailFramesPlayedTotal();
    const qint64 runOuts  = (qint64) SLiveMonitor::tailRunOutsTotal();
    qDebug() << "assert-render-policy: liveReleasedRenders" << released
             << "tailPlayedFrames" << played << "tailRunOuts" << runOuts;
    if( maxLiveReleasedRenders_ >= 0 && released > maxLiveReleasedRenders_ ) {
        qWarning() << "assert-render-policy: liveReleasedRenders" << released
                   << "exceeds" << maxLiveReleasedRenders_
                   << "- a live thread rendered a processor it does not own (the freeze"
                      " path's to render)";
        ok = false;
    }
    if( minTailPlayedFrames_ >= 0 && played < minTailPlayedFrames_ ) {
        qWarning() << "assert-render-policy: tailPlayedFrames" << played
                   << "is below the required minimum" << minTailPlayedFrames_
                   << "- the pump never played a pre-rendered hand-back tail";
        ok = false;
    }
    if( maxTailRunOuts_ >= 0 && runOuts > maxTailRunOuts_ ) {
        qWarning() << "assert-render-policy: tailRunOuts" << runOuts
                   << "exceeds" << maxTailRunOuts_
                   << "- the pump reached the end of a tail before the worker had rendered it";
        ok = false;
    }
    if( minTailRunOuts_ >= 0 && runOuts < minTailRunOuts_ ) {
        qWarning() << "assert-render-policy: tailRunOuts" << runOuts
                   << "is below the required minimum" << minTailRunOuts_;
        ok = false;
    }
    if( !ok ) return { false, nullptr };
    qDebug() << "assert-render-policy: liveThreadRefusals" << liveThread
             << "( <=" << maxLiveThreadRefusals_ << "), liveOwnedRefusals"
             << liveOwned << "( <=" << maxLiveOwnedRefusals_ << ", >="
             << minLiveOwnedRefusals_ << ")";
    return { true, nullptr };
}

void SAssertRenderPolicyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "liveThreadRefusals", QString::number( maxLiveThreadRefusals_ ) );
    elem.setAttribute( "liveOwnedRefusals", QString::number( maxLiveOwnedRefusals_ ) );
    if( minLiveOwnedRefusals_ > 0 )
        elem.setAttribute( "minLiveOwnedRefusals",
                           QString::number( minLiveOwnedRefusals_ ) );
    if( maxNodeRetries_ >= 0 )
        elem.setAttribute( "maxNodeRetries", QString::number( maxNodeRetries_ ) );
    if( maxMissPages_ >= 0 )
        elem.setAttribute( "maxMissPages", QString::number( maxMissPages_ ) );
    if( maxDepthDrops_ >= 0 )
        elem.setAttribute( "maxDepthDrops", QString::number( maxDepthDrops_ ) );
    if( minPlanDepth_ >= 0 )
        elem.setAttribute( "minPlanDepth", QString::number( minPlanDepth_ ) );
    if( maxLiveReleasedRenders_ >= 0 )
        elem.setAttribute( "liveReleasedRenders", QString::number( maxLiveReleasedRenders_ ) );
    if( minTailPlayedFrames_ >= 0 )
        elem.setAttribute( "minTailPlayedFrames", QString::number( minTailPlayedFrames_ ) );
    if( maxTailRunOuts_ >= 0 )
        elem.setAttribute( "tailRunOuts", QString::number( maxTailRunOuts_ ) );
    if( minTailRunOuts_ >= 0 )
        elem.setAttribute( "minTailRunOuts", QString::number( minTailRunOuts_ ) );
}

bool SAssertRenderPolicyAction::readXml( const QDomElement &elem, int )
{
    maxLiveThreadRefusals_ = elem.attribute( "liveThreadRefusals", "0" ).toLongLong();
    maxLiveOwnedRefusals_  = elem.attribute( "liveOwnedRefusals", "0" ).toLongLong();
    minLiveOwnedRefusals_  = elem.attribute( "minLiveOwnedRefusals", "0" ).toLongLong();
    maxNodeRetries_        = elem.attribute( "maxNodeRetries", "-1" ).toLongLong();
    maxMissPages_          = elem.attribute( "maxMissPages", "-1" ).toLongLong();
    maxDepthDrops_         = elem.attribute( "maxDepthDrops", "-1" ).toLongLong();
    minPlanDepth_          = elem.attribute( "minPlanDepth", "-1" ).toLongLong();
    maxLiveReleasedRenders_ = elem.attribute( "liveReleasedRenders", "-1" ).toLongLong();
    minTailPlayedFrames_   = elem.attribute( "minTailPlayedFrames", "-1" ).toLongLong();
    maxTailRunOuts_        = elem.attribute( "tailRunOuts", "-1" ).toLongLong();
    minTailRunOuts_        = elem.attribute( "minTailRunOuts", "-1" ).toLongLong();
    return true;
}

// --- assert-input-meter -----------------------------------------------------

QStringList SAssertInputMeterAction::knownAttributes() const
{
    return { QStringLiteral( "trackPath" ), QStringLiteral( "minPeak" ),
             QStringLiteral( "maxPeak" ),   QStringLiteral( "contains" ) };
}

SApplyResult SAssertInputMeterAction::apply( SProject *project )
{
    SApplication &app = SApplication::app();
    SLiveMonitor *mon = app.liveMonitor();
    if( !mon ) {
        qWarning() << "assert-input-meter: no live monitor";
        return { false, nullptr };
    }

    STrack *track = nullptr;
    if( project ) {
        SObject *mixer = splacements::rootNamed( project, pathRoot_ );
        track = dynamic_cast<STrack *>( splacements::laneAt( mixer, trackPath_ ) );
    }
    if( !track ) {
        qWarning() << "assert-input-meter: no track at" << qualifiedToString( pathRoot_, trackPath_ );
        return { false, nullptr };
    }

    const double peak = mon->inputPeak( track );
    const QString desc = mon->describe();
    bool ok = true;
    if( minPeak_ >= 0.0 && peak < minPeak_ ) {
        qWarning() << "assert-input-meter: input peak" << peak << "below" << minPeak_
                   << "-" << desc;
        ok = false;
    }
    if( maxPeak_ >= 0.0 && peak > maxPeak_ ) {
        qWarning() << "assert-input-meter: input peak" << peak << "above" << maxPeak_
                   << "-" << desc;
        ok = false;
    }
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning() << "assert-input-meter: live state" << desc
                   << "does not contain" << contains_;
        ok = false;
    }
    if( !ok ) return { false, nullptr };
    qDebug() << "assert-input-meter: peak" << peak << "-" << desc;
    return { true, nullptr };
}

void SAssertInputMeterAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", qualifiedToString( pathRoot_, trackPath_ ) );
    if( minPeak_ >= 0.0 ) elem.setAttribute( "minPeak", QString::number( minPeak_ ) );
    if( maxPeak_ >= 0.0 ) elem.setAttribute( "maxPeak", QString::number( maxPeak_ ) );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
}

bool SAssertInputMeterAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = parseInto( pathRoot_, elem.attribute( "trackPath" ) );
    minPeak_   = elem.attribute( "minPeak", "-1" ).toDouble();
    maxPeak_   = elem.attribute( "maxPeak", "-1" ).toDouble();
    contains_  = elem.attribute( "contains", "" );
    return true;
}

// --- assert-live-plan -------------------------------------------------------

QStringList SAssertLivePlanAction::knownAttributes() const
{
    return { QStringLiteral( "contains" ), QStringLiteral( "absent" ) };
}

SApplyResult SAssertLivePlanAction::apply( SProject * )
{
    SLiveMonitor *mon = SApplication::app().liveMonitor();
    if( !mon ) {
        qWarning() << "assert-live-plan: no live monitor";
        return { false, nullptr };
    }
    const QString desc = mon->describePlan();
    bool ok = true;
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning() << "assert-live-plan: plan" << desc << "does not contain" << contains_;
        ok = false;
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning() << "assert-live-plan: plan" << desc << "contains" << absent_;
        ok = false;
    }
    if( !ok ) return { false, nullptr };
    qDebug() << "assert-live-plan:" << desc;
    return { true, nullptr };
}

void SAssertLivePlanAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertLivePlanAction::readXml( const QDomElement &elem, int )
{
    contains_ = elem.attribute( "contains", "" );
    absent_   = elem.attribute( "absent", "" );
    return true;
}

// --- assert-audio-onset -----------------------------------------------------

QStringList SAssertAudioOnsetAction::knownAttributes() const
{
    return { QStringLiteral( "filename" ),   QStringLiteral( "channel" ),
             QStringLiteral( "startFrame" ), QStringLiteral( "threshold" ),
             QStringLiteral( "window" ),     QStringLiteral( "minFrame" ),
             QStringLiteral( "maxFrame" ),   QStringLiteral( "afterMidiIn" ),
             QStringLiteral( "refChannel" ), QStringLiteral( "fromMidiIn" ),
             QStringLiteral( "afterInputFrame" ) };
}

SApplyResult SAssertAudioOnsetAction::apply( SProject *project )
{
    if( filename_.isEmpty() ) {
        qWarning() << "assert-audio-onset: filename is required";
        return { false, nullptr };
    }
    // Two references for one difference would be a question nobody asked.
    if( afterInputFrame_ >= 0 && ( afterMidiIn_ || refChannel_ >= 0 ) ) {
        qWarning() << "assert-audio-onset: afterInputFrame is exclusive with"
                      " afterMidiIn and refChannel";
        return { false, nullptr };
    }
    if( afterMidiIn_ && refChannel_ >= 0 ) {
        qWarning() << "assert-audio-onset: afterMidiIn and refChannel are"
                      " exclusive - the bounds apply to ONE difference";
        return { false, nullptr };
    }
    QString path;
    if( !resolveOrReject( filename_, project, "assert-audio-onset", path ) )
        return { false, nullptr };

    // THE SHARED ONSET DEFINITION (QBX-228). This scan used to live here, and
    // assert-audio-energy's `anchorOnset` now needs the same answer: a window
    // anchored on the onset and an assertion about the onset that disagreed on
    // where it is would be the one thing a capture gate must not do. The
    // running-RMS reasoning is on audio::findOnsetFrame.
    // QBX-386: `fromMidiIn` starts the scan at the last injection's capture
    // frame - the same mapping afterMidiIn uses below - so a capture that
    // already holds an earlier note measures the note just played.
    qint64 scanFrom = startFrame_;
    if( fromMidiIn_ ) {
        const qint64 injected = smidiin::lastInjectedHostNs();
        std::shared_ptr<twSpeaker> speaker = SApplication::app().getSpeaker();
        audio::CaptureBackend *cap = dynamic_cast<audio::CaptureBackend *>(
            speaker ? speaker->getBackend() : nullptr );
        if( !afterMidiIn_ || injected == 0 || !cap ) {
            qWarning() << "assert-audio-onset: fromMidiIn=1 needs afterMidiIn=1, an"
                          " injection in this run and the CAPTURE audio backend";
            return { false, nullptr };
        }
        scanFrom = std::max( scanFrom, (qint64) cap->frameAtHostTime( injected ) );
    }

    // PROPOSAL 60 M10: the input frame's capture frame, through the input
    // device's own pacing anchor and the audio block log.
    qint64 inputRefFrame = -1;
    if( afterInputFrame_ >= 0 ) {
        SLiveMonitor *mon = SApplication::app().liveMonitor();
        std::shared_ptr<twSpeaker> speaker = SApplication::app().getSpeaker();
        audio::CaptureBackend *cap = dynamic_cast<audio::CaptureBackend *>(
            speaker ? speaker->getBackend() : nullptr );
        const std::int64_t h0 = mon ? mon->inputStreamStartHostNs() : 0;
        const std::uint32_t inRate = mon ? mon->inputStreamRate() : 0;
        if( h0 == 0 || inRate == 0 || !cap ) {
            qWarning() << "assert-audio-onset: afterInputFrame needs an open input"
                          " on the FILE backend (SMARAGD_AUDIO_INPUT_BACKEND=file:...)"
                          " and the CAPTURE audio backend";
            return { false, nullptr };
        }
        const std::int64_t h = h0 + (std::int64_t)( (double) afterInputFrame_
                                                    * 1.0e9 / (double) inRate );
        inputRefFrame = (qint64) cap->frameAtHostTime( h );
        scanFrom = std::max( scanFrom, inputRefFrame );
    }

    std::string err;
    int64_t absOnsetRaw = -1;
    int rate = 0;
    if( !audio::findOnsetFrame( path.toStdString(), scanFrom, channel_,
                                threshold_, window_, absOnsetRaw, err,
                                &rate ) ) {
        qWarning() << "assert-audio-onset: cannot read" << path
                   << QString::fromStdString( err );
        return { false, nullptr };
    }
    if( absOnsetRaw < 0 ) {
        qWarning() << "assert-audio-onset:" << filename_
                   << "never reaches RMS" << threshold_
                   << "- no onset from frame" << scanFrom;
        return { false, nullptr };
    }
    const qint64 absOnset = (qint64) absOnsetRaw;

    qint64 measured = absOnset;
    QString what = QStringLiteral( "onset" );
    if( afterMidiIn_ ) {
        const qint64 injected = smidiin::lastInjectedHostNs();
        if( injected == 0 ) {
            qWarning() << "assert-audio-onset: afterMidiIn=1 but nothing has been"
                          " injected in this run";
            return { false, nullptr };
        }
        std::shared_ptr<twSpeaker> speaker = SApplication::app().getSpeaker();
        audio::AudioBackend *backend = speaker ? speaker->getBackend() : nullptr;
        audio::CaptureBackend *cap =
            dynamic_cast<audio::CaptureBackend *>( backend );
        if( !cap ) {
            qWarning() << "assert-audio-onset: afterMidiIn=1 needs the CAPTURE"
                          " audio backend - there is no block log to map a host"
                          " time through. Set SMARAGD_AUDIO_BACKEND=capture.";
            return { false, nullptr };
        }
        // The dump IS what the device was handed, and frameAtHostTime answers
        // in exactly that domain, so no latency term belongs here: both sides
        // are delivery-frame indices.
        const qint64 refFrame = (qint64) cap->frameAtHostTime( injected );
        measured = absOnset - refFrame;
        what = QStringLiteral( "onset lag (note-on at capture frame %1)" )
                   .arg( refFrame );
    }

    if( inputRefFrame >= 0 ) {
        measured = absOnset - inputRefFrame;
        what = QStringLiteral( "onset lag (input frame %1 at capture frame %2)" )
                   .arg( afterInputFrame_ ).arg( inputRefFrame );
    }

    // ONE NOTE, TWO CHANNELS (QBX-271). The onset of `channel` RELATIVE to the
    // onset of `refChannel` in the SAME file, found by the same scan with the
    // same threshold and window. Two instruments panned apart and played by one
    // live note are rendered by the same pump blocks, so the difference is what
    // one instrument adds over the other and carries none of the box's
    // scheduling jitter that an absolute lag does.
    if( refChannel_ >= 0 ) {
        int64_t refOnsetRaw = -1;
        if( !audio::findOnsetFrame( path.toStdString(), startFrame_, refChannel_,
                                    threshold_, window_, refOnsetRaw, err ) ) {
            qWarning() << "assert-audio-onset: cannot read" << path
                       << QString::fromStdString( err );
            return { false, nullptr };
        }
        if( refOnsetRaw < 0 ) {
            qWarning() << "assert-audio-onset:" << filename_ << "refChannel"
                       << refChannel_ << "never reaches RMS" << threshold_
                       << "- no reference onset from frame" << startFrame_;
            return { false, nullptr };
        }
        measured = absOnset - (qint64) refOnsetRaw;
        what = QStringLiteral( "onset of channel %1 at frame %2 minus channel %3's at"
                               " frame %4" )
                   .arg( channel_ ).arg( absOnset ).arg( refChannel_ ).arg( refOnsetRaw );
    }

    const double ms = rate > 0 ? ( 1000.0 * (double) measured / rate ) : 0.0;
    qInfo().noquote() << QStringLiteral(
        "assert-audio-onset: %1 %2 = %3 frames (%4 ms at %5 Hz)" )
        .arg( filename_ ).arg( what ).arg( measured )
        .arg( QString::number( ms, 'f', 2 ) ).arg( rate );

    // With refChannel the difference may have either sign, so `maxFrame`
    // bounds its MAGNITUDE (minFrame keeps its meaning on that magnitude).
    if( refChannel_ >= 0 && measured < 0 ) measured = -measured;
    if( minFrame_ >= 0 && measured < minFrame_ ) {
        qWarning() << "assert-audio-onset:" << measured << "<" << minFrame_;
        return { false, nullptr };
    }
    if( maxFrame_ >= 0 && measured > maxFrame_ ) {
        qWarning() << "assert-audio-onset:" << measured << ">" << maxFrame_;
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertAudioOnsetAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "filename", filename_ );
    elem.setAttribute( "channel", channel_ );
    elem.setAttribute( "startFrame", QString::number( startFrame_ ) );
    elem.setAttribute( "threshold", QString::number( threshold_ ) );
    elem.setAttribute( "window", QString::number( window_ ) );
    if( minFrame_ >= 0 ) elem.setAttribute( "minFrame", QString::number( minFrame_ ) );
    if( maxFrame_ >= 0 ) elem.setAttribute( "maxFrame", QString::number( maxFrame_ ) );
    if( afterMidiIn_ ) elem.setAttribute( "afterMidiIn", "1" );
    if( fromMidiIn_ )  elem.setAttribute( "fromMidiIn", "1" );
    if( refChannel_ >= 0 ) elem.setAttribute( "refChannel", refChannel_ );
    if( afterInputFrame_ >= 0 )
        elem.setAttribute( "afterInputFrame", QString::number( afterInputFrame_ ) );
}

bool SAssertAudioOnsetAction::readXml( const QDomElement &elem, int )
{
    filename_    = elem.attribute( "filename", "" );
    channel_     = elem.attribute( "channel", "0" ).toInt();
    startFrame_  = elem.attribute( "startFrame", "0" ).toLongLong();
    threshold_   = elem.attribute( "threshold", "0.02" ).toDouble();
    window_      = elem.attribute( "window", "64" ).toLongLong();
    minFrame_    = elem.attribute( "minFrame", "-1" ).toLongLong();
    maxFrame_    = elem.attribute( "maxFrame", "-1" ).toLongLong();
    afterMidiIn_ = elem.attribute( "afterMidiIn", "0" ).toInt() != 0;
    fromMidiIn_  = elem.attribute( "fromMidiIn", "0" ).toInt() != 0;
    refChannel_  = elem.attribute( "refChannel", "-1" ).toInt();
    afterInputFrame_ = elem.attribute( "afterInputFrame", "-1" ).toLongLong();
    return true;
}

// --- assert-metronome-clicks ------------------------------------------------

QStringList SAssertMetronomeClicksAction::knownAttributes() const
{
    return { QStringLiteral( "filename" ),      QStringLiteral( "channel" ),
             QStringLiteral( "startFrame" ),    QStringLiteral( "threshold" ),
             QStringLiteral( "window" ),        QStringLiteral( "minGapFrames" ),
             QStringLiteral( "count" ),         QStringLiteral( "minCount" ),
             QStringLiteral( "maxCount" ),      QStringLiteral( "accentEvery" ),
             QStringLiteral( "intervalFrames" ),
             QStringLiteral( "toleranceFrames" ), QStringLiteral( "accentRatio" ),
             QStringLiteral( "silenceMaxRms" ), QStringLiteral( "firstFrame" ),
             QStringLiteral( "firstTolerance" ), QStringLiteral( "seamIntervals" ) };
}

SApplyResult SAssertMetronomeClicksAction::apply( SProject *project )
{
    if( filename_.isEmpty() ) {
        qWarning() << "assert-metronome-clicks: filename is required";
        return { false, nullptr };
    }
    QString path;
    if( !resolveOrReject( filename_, project, "assert-metronome-clicks", path ) )
        return { false, nullptr };

    std::string err;
    int rate = 0;
    std::vector<float> pcm;
    if( !audio::readAudioRegion( path.toStdString(), startFrame_, -1, channel_,
                                 pcm, rate, err ) ) {
        qWarning() << "assert-metronome-clicks: cannot read" << path
                   << QString::fromStdString( err );
        return { false, nullptr };
    }

    const qint64 w   = window_ > 0 ? window_ : 64;
    const qint64 gap = minGapFrames_ > 0 ? minGapFrames_ : 1;
    const qint64 n   = (qint64) pcm.size();

    // ONE PASS, running-window RMS, with a dead time after each hit so a 20 ms
    // click is one event rather than a few hundred.
    std::vector<qint64>  onsets;
    std::vector<double>  peaks;
    for( qint64 i = 0; i + w <= n; ++i ) {
        double sum = 0.0;
        for( qint64 k = 0; k < w; ++k ) sum += (double) pcm[i + k] * pcm[i + k];
        if( std::sqrt( sum / (double) w ) < threshold_ ) continue;
        onsets.push_back( startFrame_ + i );
        double pk = 0.0;
        for( qint64 k = i; k < std::min( n, i + gap ); ++k )
            pk = std::max( pk, (double) std::fabs( pcm[(std::size_t) k] ) );
        peaks.push_back( pk );
        i += gap;                       // the dead time
    }

    QStringList report;
    for( std::size_t k = 0; k < onsets.size(); ++k )
        report << QStringLiteral( "%1@%2(pk %3)" )
                      .arg( k ).arg( onsets[k] )
                      .arg( QString::number( peaks[k], 'f', 4 ) );
    qInfo().noquote() << QStringLiteral(
        "assert-metronome-clicks: %1 -> %2 click(s) at %3 Hz: %4" )
        .arg( filename_ ).arg( onsets.size() ).arg( rate )
        .arg( report.join( QStringLiteral( ", " ) ) );

    if( count_ >= 0 && (int) onsets.size() != count_ ) {
        qWarning() << "assert-metronome-clicks: expected" << count_
                   << "click(s), found" << onsets.size();
        return { false, nullptr };
    }
    if( minCount_ >= 0 && (int) onsets.size() < minCount_ ) {
        qWarning() << "assert-metronome-clicks:" << onsets.size() << "click(s) <"
                   << minCount_;
        return { false, nullptr };
    }
    if( maxCount_ >= 0 && (int) onsets.size() > maxCount_ ) {
        qWarning() << "assert-metronome-clicks:" << onsets.size() << "click(s) >"
                   << maxCount_;
        return { false, nullptr };
    }
    if( onsets.empty() ) return { true, nullptr };

    if( firstFrame_ >= 0 && firstTolerance_ >= 0 ) {
        const qint64 d = std::llabs( onsets[0] - firstFrame_ );
        qInfo().noquote() << QStringLiteral(
            "assert-metronome-clicks: first onset %1, expected %2, error %3 frames" )
            .arg( onsets[0] ).arg( firstFrame_ ).arg( d );
        if( d > firstTolerance_ ) {
            qWarning() << "assert-metronome-clicks: first onset off by" << d
                       << ">" << firstTolerance_;
            return { false, nullptr };
        }
    }

    // THE GRID, anchored on the SECOND onset (QBX-227). It used to anchor on
    // the first, which made the whole grid rest on the one onset the capture
    // start places. The accent check below already skips onset 0 and says why
    // -- "the first click of a live-lane session sits inside the RT's fade-in
    // ramp and is attenuated by construction" -- and an attenuated onset is
    // one whose DETECTED POSITION is partly the box's business: the running
    // window crosses `threshold` wherever the ramp happens to have reached it.
    //
    // MEASURED on metronome_click_while_recording, a failing and a passing run
    // of the same binary at loadavg ~14:
    //
    //   FAILED  0@0   (pk 0.2109), 1@25986, 2@49986, 3@73986, 4@97985, ...
    //   PASSED  0@995 (pk 0.2109), 1@25986, 2@49986, 3@73986, 4@97985, ...
    //
    // Onsets 1.. are an EXACT 24000 grid in both (24000, 24000, 23999, 24001)
    // and sit at the same absolute frames; only onset 0 moves, and its own
    // distance from that grid is 991 in one run and 1986 in the other against
    // a 1024 tolerance. So the old anchoring reported the capture head as a
    // grid error, and the remedy is the anchor rather than the tolerance --
    // widening to 2048 would admit a real 8 % timing defect at interval 24000.
    //
    // From the second onset the measurement is what it claims to be: the same
    // data now reads a worst error of 1 frame.
    // QBX-428: SEAMS. A change of D while the click runs leaves exactly one
    // interval that is not a beat; with `seamIntervals` the walk below takes
    // each interval from onset 1 on as either the beat or the NEXT expected
    // seam, in order, and refuses anything else -- or a seam never met.
    if( intervalFrames_ > 0 && !seams_.isEmpty() ) {
        if( onsets.size() < 3 ) {
            qWarning() << "assert-metronome-clicks: seamIntervals needs at least 3"
                       << "onsets; found" << (qint64) onsets.size();
            return { false, nullptr };
        }
        int next = 0;
        QStringList ivs;
        bool bad = false;
        for( std::size_t k = 2; k < onsets.size(); ++k ) {
            const qint64 iv = onsets[k] - onsets[k - 1];
            ivs << QString::number( iv );
            if( std::llabs( iv - intervalFrames_ ) <= tolerance_ ) continue;
            if( next < seams_.size() && std::llabs( iv - seams_[next] ) <= tolerance_ ) {
                ivs.last() += QStringLiteral( "(seam %1)" ).arg( next );
                ++next;
                continue;
            }
            ivs.last() += QStringLiteral( "(BAD)" );
            bad = true;
        }
        qInfo().noquote() << QStringLiteral(
            "assert-metronome-clicks: intervals from onset 1 = [%1]; %2 of %3 seam(s) met" )
            .arg( ivs.join( QStringLiteral( ", " ) ) ).arg( next ).arg( seams_.size() );
        if( bad || next != seams_.size() ) {
            qWarning() << "assert-metronome-clicks: an interval is neither the beat nor"
                       << "the next seam, or a seam was not met (" << next << "of"
                       << seams_.size() << ")";
            return { false, nullptr };
        }
    } else if( intervalFrames_ > 0 ) {
        // ONE anchor plus at least two points, so dropping onset 0 cannot
        // leave a grid with nothing in it. A case that asked for a grid and
        // got too few clicks is told so, rather than passing on no evidence.
        if( onsets.size() < 3 ) {
            qWarning() << "assert-metronome-clicks: intervalFrames needs at"
                       << "least 3 onsets (the grid is anchored on the SECOND,"
                       << "so onset 0 is not a grid point); found"
                       << (qint64) onsets.size();
            return { false, nullptr };
        }
        const std::size_t anchor = 1;
        qint64 worst = 0;
        QStringList errs;
        for( std::size_t k = anchor + 1; k < onsets.size(); ++k ) {
            const qint64 ideal = onsets[anchor]
                               + (qint64) ( k - anchor ) * intervalFrames_;
            const qint64 e     = onsets[k] - ideal;
            errs << QString::number( e );
            worst = std::max( worst, std::llabs( e ) );
        }
        qInfo().noquote() << QStringLiteral(
            "assert-metronome-clicks: grid errors (frames) = [%1], worst |%2| "
            "against %3, anchored on onset %4 @ %5 (onset 0 @ %6 is NOT a grid "
            "point: the capture start places it)" )
            .arg( errs.join( QStringLiteral( ", " ) ) )
            .arg( worst ).arg( tolerance_ )
            .arg( (qint64) anchor ).arg( onsets[anchor] ).arg( onsets[0] );
        if( worst > tolerance_ ) {
            qWarning() << "assert-metronome-clicks: worst grid error" << worst
                       << ">" << tolerance_;
            return { false, nullptr };
        }
    }

    // THE BAR ACCENT. The phase is SEARCHED rather than assumed to be 0: which
    // beat of the bar the first SUMMED ring entry carries depends on when the
    // device started draining, which is the box's business. What is the CODE's
    // business, and is what this asserts, is that one click in every `every` is
    // louder than every other one by at least `accentRatio`.
    if( accentRatio_ > 0.0 && accentEvery_ > 1
        && (int) onsets.size() >= accentEvery_ + 1 ) {
        double best = -1.0;
        int    bestPhase = -1;
        for( int ph = 0; ph < accentEvery_; ++ph ) {
            double minAcc = 1e30, maxOth = 0.0;
            int    nAcc = 0, nOth = 0;
            // FROM 1: the first click of a live-lane session sits inside the
            // RT's fade-in ramp and is attenuated by construction.
            for( std::size_t k = 1; k < peaks.size(); ++k ) {
                if( (int) ( k % (std::size_t) accentEvery_ ) == ph ) {
                    minAcc = std::min( minAcc, peaks[k] ); ++nAcc;
                } else {
                    maxOth = std::max( maxOth, peaks[k] ); ++nOth;
                }
            }
            if( nAcc == 0 || nOth == 0 || maxOth <= 0.0 ) continue;
            const double r = minAcc / maxOth;
            if( r > best ) { best = r; bestPhase = ph; }
        }
        qInfo().noquote() << QStringLiteral(
            "assert-metronome-clicks: accent ratio = %1 at phase %2 (>= %3)" )
            .arg( QString::number( best, 'f', 4 ) ).arg( bestPhase )
            .arg( QString::number( accentRatio_, 'f', 4 ) );
        if( best < accentRatio_ ) {
            qWarning() << "assert-metronome-clicks: best accent ratio" << best
                       << "<" << accentRatio_;
            return { false, nullptr };
        }
    }

    // SILENCE BETWEEN THE CLICKS. Without it "four clicks" is satisfied by a
    // continuous tone with four louder moments in it.
    if( silenceMaxRms_ > 0.0 && onsets.size() >= 2 ) {
        double worst = 0.0;
        for( std::size_t k = 0; k + 1 < onsets.size(); ++k ) {
            const qint64 a = onsets[k] + gap - startFrame_;
            const qint64 b = onsets[k + 1] - startFrame_;
            if( b - a < 2 * w ) continue;
            // The MIDDLE of the gap: the click's own decay tail lives at the
            // start of it, and a release ramp is not a failure.
            const qint64 from = a + ( b - a ) / 3;
            const qint64 to   = b - ( b - a ) / 8;
            double sum = 0.0;
            qint64 cnt = 0;
            for( qint64 i = from; i < to && i < n; ++i, ++cnt )
                sum += (double) pcm[(std::size_t) i] * pcm[(std::size_t) i];
            if( cnt <= 0 ) continue;
            worst = std::max( worst, std::sqrt( sum / (double) cnt ) );
        }
        qInfo().noquote() << QStringLiteral(
            "assert-metronome-clicks: loudest inter-click RMS = %1 (< %2)" )
            .arg( QString::number( worst, 'f', 6 ) )
            .arg( QString::number( silenceMaxRms_, 'f', 6 ) );
        if( worst >= silenceMaxRms_ ) {
            qWarning() << "assert-metronome-clicks: inter-click RMS" << worst
                       << ">=" << silenceMaxRms_;
            return { false, nullptr };
        }
    }
    return { true, nullptr };
}

void SAssertMetronomeClicksAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "filename", filename_ );
    elem.setAttribute( "channel", channel_ );
    elem.setAttribute( "startFrame", QString::number( startFrame_ ) );
    elem.setAttribute( "threshold", QString::number( threshold_ ) );
    elem.setAttribute( "window", QString::number( window_ ) );
    elem.setAttribute( "minGapFrames", QString::number( minGapFrames_ ) );
    if( count_ >= 0 )         elem.setAttribute( "count", count_ );
    if( minCount_ >= 0 )      elem.setAttribute( "minCount", minCount_ );
    if( maxCount_ >= 0 )      elem.setAttribute( "maxCount", maxCount_ );
    if( accentEvery_ > 0 )    elem.setAttribute( "accentEvery", accentEvery_ );
    if( intervalFrames_ > 0 ) elem.setAttribute( "intervalFrames",
                                                 QString::number( intervalFrames_ ) );
    elem.setAttribute( "toleranceFrames", QString::number( tolerance_ ) );
    if( accentRatio_ > 0.0 )   elem.setAttribute( "accentRatio",
                                                  QString::number( accentRatio_ ) );
    if( silenceMaxRms_ > 0.0 ) elem.setAttribute( "silenceMaxRms",
                                                  QString::number( silenceMaxRms_ ) );
    if( firstFrame_ >= 0 )     elem.setAttribute( "firstFrame",
                                                  QString::number( firstFrame_ ) );
    if( firstTolerance_ >= 0 ) elem.setAttribute( "firstTolerance",
                                                  QString::number( firstTolerance_ ) );
    if( !seams_.isEmpty() ) {
        QStringList l;
        for( qint64 v : seams_ ) l << QString::number( v );
        elem.setAttribute( "seamIntervals", l.join( QLatin1Char( ',' ) ) );
    }
}

bool SAssertMetronomeClicksAction::readXml( const QDomElement &elem, int )
{
    filename_       = elem.attribute( "filename", "" );
    channel_        = elem.attribute( "channel", "0" ).toInt();
    startFrame_     = elem.attribute( "startFrame", "0" ).toLongLong();
    threshold_      = elem.attribute( "threshold", "0.05" ).toDouble();
    window_         = elem.attribute( "window", "64" ).toLongLong();
    minGapFrames_   = elem.attribute( "minGapFrames", "4800" ).toLongLong();
    count_          = elem.attribute( "count", "-1" ).toInt();
    minCount_       = elem.attribute( "minCount", "-1" ).toInt();
    maxCount_       = elem.attribute( "maxCount", "-1" ).toInt();
    accentEvery_    = elem.attribute( "accentEvery", "0" ).toInt();
    intervalFrames_ = elem.attribute( "intervalFrames", "0" ).toLongLong();
    tolerance_      = elem.attribute( "toleranceFrames", "1024" ).toLongLong();
    accentRatio_    = elem.attribute( "accentRatio", "0" ).toDouble();
    silenceMaxRms_  = elem.attribute( "silenceMaxRms", "0" ).toDouble();
    firstFrame_     = elem.attribute( "firstFrame", "-1" ).toLongLong();
    firstTolerance_ = elem.attribute( "firstTolerance", "-1" ).toLongLong();
    seams_.clear();
    for( const QString &v : elem.attribute( "seamIntervals", "" )
                                .split( QLatin1Char( ',' ), Qt::SkipEmptyParts ) ) {
        bool ok = false;
        const qint64 n = v.trimmed().toLongLong( &ok );
        if( !ok || n <= 0 ) {
            qWarning() << "assert-metronome-clicks: seamIntervals entry" << v
                       << "is not a positive frame count";
            return false;
        }
        seams_ << n;
    }
    return true;
}

// --- set-input-late-block (QBX-529 test seam) -------------------------------

QStringList SSetInputLateBlockAction::knownAttributes() const
{
    return { QStringLiteral( "block" ), QStringLiteral( "ms" ) };
}

SApplyResult SSetInputLateBlockAction::apply( SProject * )
{
    audio::setFileInputLateBlockForTest( (std::uint64_t) block_,
                                         (std::int64_t)( ms_ * 1e6 ) );
    qWarning() << "set-input-late-block: TEST FAULT - the next file-input session delivers"
               << "block" << block_ << ms_ << "ms late";
    return { true, nullptr };
}

void SSetInputLateBlockAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "block", QString::number( block_ ) );
    elem.setAttribute( "ms", QString::number( ms_ ) );
}

bool SSetInputLateBlockAction::readXml( const QDomElement &elem, int )
{
    bool ok1 = false, ok2 = false;
    block_ = elem.attribute( "block", "8" ).toLongLong( &ok1 );
    ms_    = elem.attribute( "ms", "30" ).toDouble( &ok2 );
    return ok1 && ok2 && block_ >= 0 && ms_ > 0.0;
}

// --- assert-audio-holes (QBX-529) --------------------------------------------

QStringList SAssertAudioHolesAction::knownAttributes() const
{
    return { QStringLiteral( "filename" ), QStringLiteral( "channel" ),
             QStringLiteral( "startFrame" ), QStringLiteral( "frameCount" ),
             QStringLiteral( "threshold" ), QStringLiteral( "minFrames" ),
             QStringLiteral( "maxFrames" ), QStringLiteral( "minHoles" ),
             QStringLiteral( "maxHoles" ) };
}

SApplyResult SAssertAudioHolesAction::apply( SProject *project )
{
    if( filename_.isEmpty() ) {
        qWarning() << "assert-audio-holes: filename is required";
        return { false, nullptr };
    }
    QString path;
    if( !resolveOrReject( filename_, project, "assert-audio-holes", path ) )
        return { false, nullptr };
    std::vector<float> x;
    int rate = 0;
    std::string err;
    if( !audio::readAudioRegion( path.toStdString(), startFrame_, frameCount_, channel_,
                                 x, rate, err ) ) {
        qWarning() << "assert-audio-holes: cannot read" << path << ":"
                   << QString::fromStdString( err );
        return { false, nullptr };
    }
    const float thr = (float) threshold_;
    std::size_t first = x.size(), last = 0;
    for( std::size_t i = 0; i < x.size(); ++i )
        if( std::fabs( x[i] ) > thr ) { if( first == x.size() ) first = i; last = i; }
    int holes = 0;
    QStringList where;
    if( first < x.size() ) {
        std::size_t runStart = 0;
        bool inRun = false;
        for( std::size_t i = first; i <= last; ++i ) {
            const bool quiet = std::fabs( x[i] ) <= thr;
            if( quiet && !inRun ) { inRun = true; runStart = i; }
            if( !quiet && inRun ) {
                inRun = false;
                const qint64 len = (qint64)( i - runStart );
                if( len >= minFrames_ && len <= maxFrames_ ) {
                    ++holes;
                    where << QStringLiteral( "%1+%2" )
                                 .arg( (qint64) runStart + startFrame_ ).arg( len );
                }
            }
        }
    }
    const bool ok = holes >= minHoles_ && holes <= maxHoles_;
    const QString msg = QStringLiteral( "assert-audio-holes: %1 channel %2: %3 hole(s) of"
                                        " %4..%5 frames inside the sounding span [%6, %7)"
                                        "%8, expected %9..%10" )
                            .arg( filename_ ).arg( channel_ ).arg( holes )
                            .arg( minFrames_ ).arg( maxFrames_ )
                            .arg( first < x.size() ? (qint64) first + startFrame_ : -1 )
                            .arg( first < x.size() ? (qint64) last + 1 + startFrame_ : -1 )
                            .arg( where.isEmpty() ? QString()
                                                  : QStringLiteral( " at " ) + where.join( ' ' ) )
                            .arg( minHoles_ ).arg( maxHoles_ );
    if( ok ) qDebug().noquote() << msg;
    else     qWarning().noquote() << msg;
    return { ok, nullptr };
}

void SAssertAudioHolesAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "filename", filename_ );
    elem.setAttribute( "channel", QString::number( channel_ ) );
    elem.setAttribute( "startFrame", QString::number( startFrame_ ) );
    elem.setAttribute( "frameCount", QString::number( frameCount_ ) );
    elem.setAttribute( "threshold", QString::number( threshold_ ) );
    elem.setAttribute( "minFrames", QString::number( minFrames_ ) );
    elem.setAttribute( "maxFrames", QString::number( maxFrames_ ) );
    elem.setAttribute( "minHoles", QString::number( minHoles_ ) );
    elem.setAttribute( "maxHoles", QString::number( maxHoles_ ) );
}

bool SAssertAudioHolesAction::readXml( const QDomElement &elem, int )
{
    bool ok[8] = {};
    filename_   = elem.attribute( "filename", "" );
    channel_    = elem.attribute( "channel", "0" ).toInt( &ok[0] );
    startFrame_ = elem.attribute( "startFrame", "0" ).toLongLong( &ok[1] );
    frameCount_ = elem.attribute( "frameCount", "-1" ).toLongLong( &ok[2] );
    threshold_  = elem.attribute( "threshold", "0.0001" ).toDouble( &ok[3] );
    minFrames_  = elem.attribute( "minFrames", "256" ).toLongLong( &ok[4] );
    maxFrames_  = elem.attribute( "maxFrames", "4096" ).toLongLong( &ok[5] );
    minHoles_   = elem.attribute( "minHoles", "0" ).toInt( &ok[6] );
    maxHoles_   = elem.attribute( "maxHoles", "0" ).toInt( &ok[7] );
    for( bool b : ok ) if( !b ) return false;
    return true;
}

static const bool s_reg_live_test_actions = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-monitor-latency" ),
        []{ return new SAssertMonitorLatencyAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-audio-continuity" ),
        []{ return new SAssertAudioContinuityAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-render-policy" ),
        []{ return new SAssertRenderPolicyAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-input-meter" ),
        []{ return new SAssertInputMeterAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-live-plan" ),
        []{ return new SAssertLivePlanAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-frozen-lane" ),
        []{ return new SAssertFrozenLaneAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "inject-frozen-miss" ),
        []{ return new SInjectFrozenMissAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "inject-pump-late" ),
        []{ return new SInjectPumpLateAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "inject-seek-late" ),
        []{ return new SInjectSeekLateAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "inject-late-pages" ),
        []{ return new SInjectLatePagesAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "inject-slow-chase" ),
        []{ return new SInjectSlowChaseAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-live-tail-cap" ),
        []{ return new SSetLiveTailCapAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-live-tail-pace" ),
        []{ return new SSetLiveTailPaceAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "wait-live-handback" ),
        []{ return new SWaitLiveHandbackAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-reroot-stale" ),
        []{ return new SSetRerootStaleAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-readahead-hold" ),
        []{ return new SSetReadaheadHoldAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-reroot-cache-hold" ),
        []{ return new SSetRerootCacheHoldAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-reroot-master-edit" ),
        []{ return new SSetRerootMasterEditAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-arm-interleave" ),
        []{ return new SSetArmInterleaveAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-audio-onset" ),
        []{ return new SAssertAudioOnsetAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-metronome-clicks" ),
        []{ return new SAssertMetronomeClicksAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-input-late-block" ),
        []{ return new SSetInputLateBlockAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-audio-holes" ),
        []{ return new SAssertAudioHolesAction; } ),
    true );

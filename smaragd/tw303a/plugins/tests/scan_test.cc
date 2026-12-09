// plugins_scan_test — the scanner/cache gate for proposal 08 M2.
//
// What is actually asserted here, in the order a user meets it:
//   1. a cold scan finds a real CLAP module and records a corrupt one as failed
//   2. the second scan probes NOTHING (cache hit on path+size+mtime+version)
//   3. changing a module's mtime re-probes exactly that module
//   4. a failed record is STICKY — the corrupt module is never probed again,
//      which is what stops one bad plugin from costing a probe every launch
//   5. rescan( force ) clears the remembered failures
//   6. the cache survives a fresh registry instance (it is on disk, keyed by
//      scannerVersion) and its failed record is still a failed record
//   7. the out-of-process probe reaches the same verdicts, and a corrupt module
//      does not take the caller down
//   8. rescanAsync() + waitForScan() runs a scan off the calling thread
//
// The "real module" is the in-repo fixture twtestclap.clap, so nothing has to be
// installed. The "bad module" is a file of garbage with a .clap name: it is the
// cheapest thing that makes both the in-process loader and the probe refuse it.
// A module that HANGS (the Timeout record) has no cheap fixture and is covered
// by the code path's shared handling plus the manual pass, not by this test.

#include "tw/plugins/twplugindescriptor.h"
#include "tw/plugins/twpluginsearchpaths.h"

#include "twpluginscancache.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QString>

#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace audio {

namespace {

int gFailures = 0;

bool check( bool ok, const std::string &what )
{
    if( ok ) {
        std::cout << "  ok   " << what << std::endl;
    } else {
        std::cerr << "  FAIL " << what << std::endl;
        ++gFailures;
    }
    return ok;
}

std::string statsLine( const twPluginScanStats &s )
{
    return "found=" + std::to_string( s.modulesFound )
         + " probed=" + std::to_string( s.modulesProbed )
         + " cached=" + std::to_string( s.modulesCached )
         + " skipped=" + std::to_string( s.modulesSkipped )
         + " failed=" + std::to_string( s.modulesFailed )
         + " plugins=" + std::to_string( s.pluginsFound );
}

bool hasUid( const std::vector<twPluginDescriptor> &v, const std::string &uid )
{
    for( const twPluginDescriptor &d : v )
        if( d.uid == uid ) return true;
    return false;
}

// Give a file an explicitly different modification time. Doing it by hand
// instead of rewriting the file makes the assertion about the CACHE KEY, not
// about filesystem timestamp granularity.
bool setMtime( const QString &path, qint64 msSinceEpoch )
{
    QFile f( path );
    if( !f.open( QIODevice::ReadWrite ) ) return false;
    const bool ok = f.setFileTime( QDateTime::fromMSecsSinceEpoch( msSinceEpoch ),
                                   QFileDevice::FileModificationTime );
    f.close();
    return ok;
}

bool writeGarbage( const QString &path )
{
    QFile f( path );
    if( !f.open( QIODevice::WriteOnly | QIODevice::Truncate ) ) return false;
    // Not a PE/ELF/Mach-O image by any reading: the loader must refuse it.
    const QByteArray junk( 4096, '\x7f' );
    f.write( junk );
    f.close();
    return true;
}

const char *kGainUid = "tw.test.clap.gain";

}  // namespace
}  // namespace audio

int main( int argc, char **argv )
{
    // QProcess (the out-of-process probe) needs a QCoreApplication instance.
    QCoreApplication app( argc, argv );

    using namespace audio;

    std::cout << "=== plugin search-path defaults ===" << std::endl;
    {
        const std::vector<std::string> clap = twPluginSearchPaths::defaults( "clap" );
        check( !clap.empty(), "defaults(\"clap\") offers at least one location" );
        for( const std::string &d : clap )
            std::cout << "       " << d << std::endl;
        check( twPluginSearchPaths::defaults( "nonesuch" ).empty(),
               "defaults() refuses an unknown format instead of guessing" );
    }

    // ---- a scratch tree with one real module and one corrupt one ------------
    const QString root = QDir( QDir::tempPath() ).filePath(
        QString( "smaragd_scan_test_%1" ).arg( QCoreApplication::applicationPid() ) );
    QDir( root ).removeRecursively();
    const QString modDir   = QDir( root ).filePath( "plugins" );
    const QString cachePath = QDir( root ).filePath( "plugincache.json" );
    if( !QDir().mkpath( modDir ) ) {
        std::cerr << "  FAIL cannot create " << modDir.toStdString() << std::endl;
        return 1;
    }
    const QString goodMod   = QDir( modDir ).filePath( "testgain.clap" );
    const QString brokenMod = QDir( modDir ).filePath( "broken.clap" );

#ifdef TW_TESTCLAP_PATH
    const bool haveFixture = QFile::copy( QString( TW_TESTCLAP_PATH ), goodMod );
    audio::check( haveFixture, "copied the twtestclap.clap fixture into the scan tree" );
#else
    const bool haveFixture = false;
    std::cout << "  note this build has no CLAP support; only the corrupt-module "
                 "and cache paths are exercised" << std::endl;
#endif
    audio::check( audio::writeGarbage( brokenMod ), "wrote a corrupt broken.clap" );

    const int expectFound = haveFixture ? 2 : 1;
    const int expectOk    = haveFixture ? 1 : 0;

    // ---- 1..5: in-process probing, which is the pure cache-logic case -------
    std::cout << "=== cache miss / hit / invalidate / stickiness (in-process) ==="
              << std::endl;
    {
        twPluginRegistry reg;
        reg.setSearchPaths( { modDir.toStdString() } );
        reg.setCachePath( cachePath.toStdString() );

        reg.rescan( false );
        twPluginScanStats s = reg.scanStats();
        std::cout << "       cold: " << audio::statsLine( s ) << std::endl;
        audio::check( s.modulesFound == expectFound, "cold scan sees both module files" );
        audio::check( s.modulesProbed == expectFound, "cold scan probes every module" );
        audio::check( s.modulesCached == 0 && s.modulesSkipped == 0,
                      "cold scan has nothing cached and nothing skipped" );
        audio::check( s.modulesFailed == 1, "the corrupt module is recorded as failed" );
        if( haveFixture )
            audio::check( audio::hasUid( reg.plugins(), audio::kGainUid ),
                          "the fixture's plugin is in the registry" );
        audio::check( audio::hasUid( reg.plugins(), "tw.passthrough" ),
                      "the built-in plugin is still listed after a scan" );

        reg.rescan( false );
        s = reg.scanStats();
        std::cout << "       warm: " << audio::statsLine( s ) << std::endl;
        audio::check( s.modulesProbed == 0, "the second scan probes NOTHING" );
        audio::check( s.modulesCached == expectOk, "the good module is served from cache" );
        audio::check( s.modulesSkipped == 1,
                      "the failed record is sticky: the corrupt module is skipped" );
        if( haveFixture )
            audio::check( audio::hasUid( reg.plugins(), audio::kGainUid ),
                          "a cache-served scan still yields the plugin" );

        if( haveFixture ) {
            audio::check( audio::setMtime( goodMod,
                              QDateTime::currentMSecsSinceEpoch() - 3600 * 1000 ),
                          "changed the good module's mtime" );
            reg.rescan( false );
            s = reg.scanStats();
            std::cout << "       touched: " << audio::statsLine( s ) << std::endl;
            audio::check( s.modulesProbed == 1,
                          "an mtime change re-probes exactly that module" );
            audio::check( s.modulesCached == 0, "...and nothing is served from cache" );
            audio::check( s.modulesSkipped == 1,
                          "...while the corrupt module stays skipped" );
            audio::check( audio::hasUid( reg.plugins(), audio::kGainUid ),
                          "the re-probed plugin is back in the registry" );
        }

        reg.rescan( true );
        s = reg.scanStats();
        std::cout << "       forced: " << audio::statsLine( s ) << std::endl;
        audio::check( s.modulesProbed == expectFound, "force re-probes everything" );
        audio::check( s.modulesSkipped == 0, "force clears the remembered failures" );
        audio::check( s.modulesFailed == 1, "the corrupt module fails again" );

        twPluginDescriptor found;
        if( haveFixture ) {
            audio::check( reg.findByUid( "clap", audio::kGainUid, found ),
                          "findByUid resolves the scanned plugin" );
            audio::check( found.path == goodMod.toStdString(),
                          "...to the module file it was scanned from" );
            audio::check( found.io.audioInputs == 2 && found.io.audioOutputs == 2,
                          "...with the module's real channel counts" );
        }
        audio::check( !reg.findByUid( "clap", "nope.not.here", found ),
                      "findByUid refuses an unknown uid" );
    }

    // ---- 6: the cache is on disk and a fresh registry trusts it -------------
    std::cout << "=== the cache survives a new registry instance ===" << std::endl;
    {
        audio::check( QFileInfo::exists( cachePath ), "plugincache.json was written" );

        std::map<std::string, twPluginModuleRecord> table;
        audio::check( loadPluginScanCache( cachePath.toStdString(),
                                           twPluginRegistry::kScannerVersion, table ),
                      "the cache file parses" );
        auto brokenRec = table.find( brokenMod.toStdString() );
        audio::check( brokenRec != table.end(), "the corrupt module has a record" );
        if( brokenRec != table.end() )
            audio::check( brokenRec->second.status != twPluginModuleStatus::Ok,
                          "...and it is not an 'ok' record" );

        twPluginRegistry reg2;
        reg2.setSearchPaths( { modDir.toStdString() } );
        reg2.setCachePath( cachePath.toStdString() );
        reg2.rescan( false );
        const twPluginScanStats s = reg2.scanStats();
        std::cout << "       reloaded: " << audio::statsLine( s ) << std::endl;
        audio::check( s.modulesProbed == 0,
                      "a fresh registry probes nothing: the cache came off disk" );
        audio::check( s.modulesSkipped == 1,
                      "the failed record is still remembered across instances" );
        if( haveFixture )
            audio::check( audio::hasUid( reg2.plugins(), audio::kGainUid ),
                          "and the plugin is available without loading the module" );

        // A cache written by a different scanner version must be discarded
        // wholesale, not partially trusted.
        std::map<std::string, twPluginModuleRecord> other;
        audio::check( !loadPluginScanCache( cachePath.toStdString(),
                                            twPluginRegistry::kScannerVersion + 1,
                                            other ),
                      "a cache from another scannerVersion is refused" );
        audio::check( other.empty(), "...and yields nothing partially trusted" );
    }

    // ---- 6b: AC7 — a previous-version cache is invalidated and rescanned ONCE
    //
    // kScannerVersion went 1 -> 2 in proposal 37 P2, and 2 -> 3 in proposal 55
    // M1 (AC1.6), each time because the descriptor gained fields an older
    // record cannot supply. The concrete promise is: an existing cache from the
    // previous build is thrown away, every module is re-probed exactly once,
    // and the SECOND scan is a cache hit again — i.e. the invalidation is a
    // one-off, not a permanent cold start. Written against kScannerVersion - 1,
    // so it is the shape of the CURRENT bump, whichever that is.
    std::cout << "=== a previous-version (v" << ( twPluginRegistry::kScannerVersion - 1 )
              << ") cache is invalidated once ===" << std::endl;
    {
        const QString v1Cache = QDir( root ).filePath( "plugincache_v1.json" );

        // Write a well-formed cache that CLAIMS version 1 and holds a record for
        // every module — the shape the previous build left behind.
        {
            twPluginRegistry warm;
            warm.setSearchPaths( { modDir.toStdString() } );
            warm.setCachePath( v1Cache.toStdString() );
            warm.rescan( true );

            QFile f( v1Cache );
            if( audio::check( f.open( QIODevice::ReadOnly ),
                              "the freshly written cache is readable" ) ) {
                const QByteArray raw = f.readAll();
                f.close();
                QJsonDocument doc = QJsonDocument::fromJson( raw );
                QJsonObject   root2 = doc.object();
                audio::check( root2.value( "scannerVersion" ).toInt( -1 ) == 3,
                              "this build writes scannerVersion 3" );
                // pretend it came from the previous build
                root2["scannerVersion"] = twPluginRegistry::kScannerVersion - 1;
                if( f.open( QIODevice::WriteOnly | QIODevice::Truncate ) ) {
                    f.write( QJsonDocument( root2 ).toJson( QJsonDocument::Compact ) );
                    f.close();
                }
            }
        }

        twPluginRegistry reg;
        reg.setSearchPaths( { modDir.toStdString() } );
        reg.setCachePath( v1Cache.toStdString() );

        reg.rescan( false );   // NOT forced: the version alone must invalidate it
        const twPluginScanStats s = reg.scanStats();
        std::cout << "       after v1: " << audio::statsLine( s ) << std::endl;
        audio::check( s.modulesProbed == expectFound,
                      "a previous-version cache is discarded and every module is re-probed" );
        audio::check( s.modulesCached == 0, "...nothing was served from it" );

        reg.rescan( false );
        const twPluginScanStats s2 = reg.scanStats();
        audio::check( s2.modulesProbed == 0,
                      "the rescan happened ONCE: the next scan hits the new cache" );
    }

    // ---- 7: the same verdicts through the out-of-process probe --------------
#ifdef TW_PLUGINPROBE_PATH
    std::cout << "=== out-of-process probe (" << TW_PLUGINPROBE_PATH << ") ===" << std::endl;
    {
        const QString probeCache = QDir( root ).filePath( "plugincache_probe.json" );
        twPluginRegistry reg;
        reg.setSearchPaths( { modDir.toStdString() } );
        reg.setCachePath( probeCache.toStdString() );
        reg.setProbeExecutable( QString( TW_PLUGINPROBE_PATH ).toStdString() );
        reg.setProbeTimeoutMs( 30000 );

        reg.rescan( true );
        const twPluginScanStats s = reg.scanStats();
        std::cout << "       probed: " << audio::statsLine( s ) << std::endl;
        audio::check( s.modulesProbed == expectFound,
                      "the probe was run for every module" );
        audio::check( s.modulesFailed == 1,
                      "the corrupt module fails in the probe, and we are still alive" );
        if( haveFixture ) {
            audio::check( audio::hasUid( reg.plugins(), audio::kGainUid ),
                          "the probe's JSON round-trips the plugin descriptor" );
            twPluginDescriptor d;
            reg.findByUid( "clap", audio::kGainUid, d );
            audio::check( d.io.audioInputs == 2 && d.io.audioOutputs == 2,
                          "...including the real channel counts" );
            audio::check( d.name == "Smaragd Test Gain",
                          "...and the plugin name" );

            // AC7: the probe's JSON schema carries the scanner-v2 fields. The
            // gain effect has none of them set, so the discriminating case is
            // the SINE instrument from the same module.
            audio::check( !d.acceptsNotes && d.nOutBuses == 1 &&
                              d.outBusChannels.size() == 1 && d.outBusChannels[0] == 2,
                          "...and the effect's (empty) event fields + its one bus" );

            twPluginDescriptor sine;
            if( audio::check( reg.findByUid( "clap", "tw.test.clap.sine", sine ),
                              "the probe also reports the sine instrument" ) ) {
                audio::check( sine.isInstrument && sine.acceptsNotes &&
                                  sine.eventPortsIn == 1 && !sine.emitsNotes,
                              "...with its INSTRUMENT feature and its note port" );
                audio::check( sine.nOutBuses == 2 && sine.outBusChannels.size() == 2 &&
                                  sine.outBusChannels[0] == 2 &&
                                  sine.outBusChannels[1] == 1,
                              "...and both output buses (stereo main + mono aux)" );
                audio::check( sine.nInBuses == 0 && sine.inBusChannels.empty(),
                              "...and no audio input bus" );
            }
            // Proposal 55 AC1.6: the probe's JSON carries the scanner-v3 INPUT
            // bus fields, and the split fixture's aux is its second output bus.
            audio::check( d.nInBuses == 1 && d.inBusChannels.size() == 1 &&
                              d.inBusChannels[0] == 2,
                          "...and the effect's one stereo INPUT bus (scanner v3)" );
            twPluginDescriptor split;
            if( audio::check( reg.findByUid( "clap", "tw.test.clap.split", split ),
                              "the probe also reports the split effect" ) ) {
                audio::check( split.nOutBuses == 2 && split.outBusChannels.size() == 2 &&
                                  split.outBusChannels[0] == 2 &&
                                  split.outBusChannels[1] == 2,
                              "...with its stereo main AND stereo aux output bus" );
                audio::check( split.nInBuses == 1 && split.inBusChannels.size() == 1 &&
                                  split.inBusChannels[0] == 2,
                              "...and its one stereo input bus" );
            }
            // Proposal 55 M3: the duck's sidechain is its second INPUT bus.
            twPluginDescriptor duck;
            if( audio::check( reg.findByUid( "clap", "tw.test.clap.duck", duck ),
                              "the probe also reports the duck" ) ) {
                audio::check( duck.nInBuses == 2 && duck.inBusChannels.size() == 2 &&
                                  duck.inBusChannels[0] == 2 && duck.inBusChannels[1] == 2,
                              "...with its stereo main AND stereo sidechain input bus" );
            }
            // Proposal 60 M1: the PDC fixture is one more id in the module.
            twPluginDescriptor latency;
            if( audio::check( reg.findByUid( "clap", "tw.test.clap.latency", latency ),
                              "the probe also reports the latency fixture" ) )
                audio::check( latency.io.audioInputs == 2 && latency.io.audioOutputs == 2 &&
                                  !latency.isInstrument,
                              "...as a 2-in / 2-out effect" );

            twPluginDescriptor arp;
            if( audio::check( reg.findByUid( "clap", "tw.test.clap.arp", arp ),
                              "the probe also reports the arpeggiator" ) ) {
                audio::check( arp.acceptsNotes && arp.emitsNotes &&
                                  arp.eventPortsIn == 1 && arp.eventPortsOut == 1,
                              "...with note ports in AND out" );
                audio::check( arp.nOutBuses == 0,
                              "...and no audio output bus at all" );
            }
        }

        reg.rescan( false );
        const twPluginScanStats s2 = reg.scanStats();
        audio::check( s2.modulesProbed == 0,
                      "no process is spawned when the cache is warm" );
        audio::check( s2.modulesSkipped == 1,
                      "the corrupt module is not re-probed on the next scan" );
    }
#else
    std::cout << "  note no probe executable in this build; the out-of-process "
                 "half is skipped" << std::endl;
#endif

    // ---- 7b: the probe under a non-ASCII directory (QBX-403) ----------------
    //
    // The probe takes the module path on its command line. On Windows the
    // narrow argv is the ANSI code page, so a module under C:\Users\Jörg\ or a
    // CJK folder used to fail its probe and never appear in a scan, although the
    // in-process loaders open it. The probe now reads the wide command line
    // (tw/core/twutf8args.h). This section runs the APP's scan path -- the
    // registry spawning the probe through QProcess -- on a CLAP (and a VST3,
    // where the build has the fixture) under a directory named with a Latin-1
    // letter AND two characters outside every ANSI code page, then runs the
    // probe directly and checks the path it echoes.
    //
    // On Linux and macOS argv already is UTF-8, so this passes with or without
    // the Windows branch; what it holds there is the whole channel (QProcess
    // argument -> probe -> loader -> JSON) for a non-ASCII path. It is a real
    // check of the fix only where it runs on Windows.
#if defined( TW_PLUGINPROBE_PATH ) && defined( TW_TESTCLAP_PATH )
    std::cout << "=== the probe under a non-ASCII directory (QBX-403) ===" << std::endl;
    {
        // qbx403_ä_日本, spelled as UTF-8 bytes so the source encoding the
        // compiler assumes cannot change it.
        const QString uniDir = QDir( root ).filePath(
            QString::fromUtf8( "qbx403_\xC3\xA4_\xE6\x97\xA5\xE6\x9C\xAC" ) );
        const QString uniCache = QDir( root ).filePath( "plugincache_qbx403.json" );
        const QString uniClap  = QDir( uniDir ).filePath( "testgain.clap" );
        bool copied = QDir().mkpath( uniDir )
                      && QFile::copy( QString( TW_TESTCLAP_PATH ), uniClap );
        int  nMods  = 1;
#ifdef TW_TESTVST3_PATH
        const QString uniVst3 = QDir( uniDir ).filePath( "testgain.vst3" );
        copied = copied && QFile::copy( QString( TW_TESTVST3_PATH ), uniVst3 );
        nMods  = 2;
#endif
        if( audio::check( copied, "copied the fixtures under the non-ASCII directory" ) ) {
            twPluginRegistry reg;
            reg.setSearchPaths( { uniDir.toStdString() } );
            reg.setCachePath( uniCache.toStdString() );
            reg.setProbeExecutable( QString( TW_PLUGINPROBE_PATH ).toStdString() );
            reg.setProbeTimeoutMs( 30000 );
            reg.rescan( true );
            const twPluginScanStats s = reg.scanStats();
            std::cout << "       non-ASCII: " << audio::statsLine( s ) << std::endl;
            audio::check( s.modulesFound == nMods && s.modulesProbed == nMods,
                          "every module under the non-ASCII directory went to the probe" );
            audio::check( s.modulesFailed == 0,
                          "...and the probe failed none of them" );

            twPluginDescriptor gain;
            if( audio::check( reg.findByUid( "clap", audio::kGainUid, gain ),
                              "the CLAP under the non-ASCII directory is listed" ) )
                audio::check( gain.path == uniClap.toStdString(),
                              "...at its UTF-8 path" );
#ifdef TW_TESTVST3_PATH
            bool vst3Listed = false;
            for( const twPluginDescriptor &d : reg.plugins() )
                if( d.format == "vst3" && d.path == uniVst3.toStdString() )
                    vst3Listed = true;
            audio::check( vst3Listed, "the VST3 under the non-ASCII directory is listed" );
#endif
        }

        // The probe by itself: it must open the module by the path it was given
        // and echo that same path in its JSON. The registry ignores the echoed
        // path (it knows where it probed), so only this check sees the probe
        // decode its argument in a different encoding than the one it was sent.
        if( copied ) {
            QProcess p;
            p.setProgram( QString( TW_PLUGINPROBE_PATH ) );
            p.setArguments( QStringList() << uniClap );
            p.setProcessChannelMode( QProcess::SeparateChannels );
            p.start();
            const bool done = p.waitForFinished( 30000 );
            audio::check( done && p.exitStatus() == QProcess::NormalExit
                              && p.exitCode() == 0,
                          "the probe run directly on the non-ASCII path exits 0" );
            const QByteArray raw = p.readAllStandardOutput();
            const int b = raw.indexOf( TW_PROBE_JSON_BEGIN );
            const int e = raw.indexOf( TW_PROBE_JSON_END );
            QJsonObject obj;
            if( b >= 0 && e > b ) {
                const int from = b + (int) sizeof( TW_PROBE_JSON_BEGIN ) - 1;
                obj = QJsonDocument::fromJson( raw.mid( from, e - from ) ).object();
            }
            audio::check( obj.value( "path" ).toString() == uniClap,
                          "...and echoes the path it was given, unmangled" );
            audio::check( !obj.value( "plugins" ).toArray().isEmpty(),
                          "...with the descriptors of the module it opened" );
        }
    }
#endif

    // ---- 8: the scan really does run off the calling thread -----------------
    std::cout << "=== rescanAsync ===" << std::endl;
    {
        twPluginRegistry reg;
        reg.setSearchPaths( { modDir.toStdString() } );
        reg.setCachePath( cachePath.toStdString() );
        audio::check( reg.rescanAsync( false ), "rescanAsync started a scan" );
        // plugins() must remain answerable while the worker runs — that is the
        // reason it returns by value instead of by const reference.
        (void) reg.plugins();
        (void) reg.scanStats();
        reg.waitForScan();
        audio::check( !reg.isScanning(), "the scan thread finished and was joined" );
        audio::check( reg.scanStats().modulesFound == expectFound,
                      "the async scan produced the same module count" );
    }

    // ---- 9: .vst3 discovery (proposal 08 M6) --------------------------------
    //
    // Its own tree and its own registry, deliberately: the counts above are
    // asserted exactly, and threading a second format through them would couple
    // two unrelated properties. What matters here is only that the scanner now
    // REPORTS .vst3 — before M6 formatForFile() returned nullptr for it on
    // purpose, so that an unloadable module could not be cached as a permanent
    // failure.
#ifdef TW_TESTVST3_PATH
    std::cout << "=== .vst3 discovery ===" << std::endl;
    {
        const QString v3Dir   = QDir( root ).filePath( "vst3" );
        const QString v3Cache = QDir( root ).filePath( "plugincache_vst3.json" );
        QDir().mkpath( v3Dir );
        const QString v3Mod = QDir( v3Dir ).filePath( "testgain.vst3" );
        if( audio::check( QFile::copy( QString( TW_TESTVST3_PATH ), v3Mod ),
                          "copied the twtestvst3.vst3 fixture into a scan tree" ) ) {
            twPluginRegistry reg;
            reg.setSearchPaths( { v3Dir.toStdString() } );
            reg.setCachePath( v3Cache.toStdString() );

            reg.rescan( false );
            const twPluginScanStats s = reg.scanStats();
            std::cout << "       vst3: " << audio::statsLine( s ) << std::endl;
            audio::check( s.modulesFound == 1, "the scanner reports a .vst3 module file" );
            audio::check( s.modulesProbed == 1, "...and probes it" );
            audio::check( s.modulesFailed == 0, "...successfully" );

            // THREE vst3 descriptors since proposal 55 M1 (the gain effect,
            // the SPLIT sine instrument and TestSplit); the instrument's
            // controller class is not an audio-effect class and must not appear.
            const std::vector<twPluginDescriptor> all = reg.plugins();
            const twPluginDescriptor *v3   = nullptr;
            const twPluginDescriptor *sine = nullptr;
            const twPluginDescriptor *split = nullptr;
            const twPluginDescriptor *duck  = nullptr;
            const twPluginDescriptor *latency = nullptr;
            int nVst3 = 0;
            for( const twPluginDescriptor &d : all ) {
                if( d.format != "vst3" ) continue;
                ++nVst3;
                if( d.name == "TW Test VST3 Gain" ) v3 = &d;
                if( d.name == "TW Test VST3 Sine" ) sine = &d;
                if( d.name == "TW Test VST3 Split" ) split = &d;
                if( d.name == "TW Test VST3 Duck" )  duck  = &d;
                if( d.name == "TW Test VST3 Latency" ) latency = &d;
            }
            if( audio::check( latency != nullptr, "TestLatency was scanned" ) )
                audio::check( latency->io.audioInputs == 2 && latency->io.audioOutputs == 2 &&
                                  !latency->isInstrument,
                              "...as a 2-in / 2-out effect" );
            // FOUR since proposal 55 M3 (TestDuck). FIVE since proposal 60
            // M1 (TestLatency, the PDC fixture's twin).
            audio::check( nVst3 == 5, "all five audio-effect classes reached the registry" );
            if( audio::check( duck != nullptr, "TestDuck was scanned" ) )
                audio::check( duck->nInBuses == 2 && duck->inBusChannels.size() == 2 &&
                                  duck->inBusChannels[0] == 2 && duck->inBusChannels[1] == 2,
                              "...with its stereo main AND stereo sidechain input bus" );
            if( audio::check( v3 != nullptr, "a format=\"vst3\" descriptor reached the registry" ) ) {
                audio::check( v3->uid.size() == 32, "its uid is a 32-hex-digit class id" );
                audio::check( v3->name == "TW Test VST3 Gain", "its name is the class name" );
                audio::check( v3->io.audioInputs == 2 && v3->io.audioOutputs == 2,
                              "its I/O came from a live instance" );

                twPluginDescriptor byUid;
                audio::check( reg.findByUid( "vst3", v3->uid, byUid ),
                              "findByUid resolves it, as a saved project would" );
            }
            // AC7: the SCANNER (version 2) records the event/bus fields, and
            // they survive the cache round trip below.
            if( audio::check( sine != nullptr, "the SPLIT instrument was scanned" ) ) {
                audio::check( sine->isInstrument, "...as an instrument" );
                audio::check( sine->acceptsNotes && sine->eventPortsIn == 1,
                              "...with its kEvent input bus recorded" );
                audio::check( !sine->emitsNotes && sine->eventPortsOut == 0,
                              "...and no event output" );
                audio::check( sine->nOutBuses == 1 && sine->outBusChannels.size() == 1 &&
                                  sine->outBusChannels[0] == 2,
                              "...and one stereo output bus" );
                audio::check( sine->nInBuses == 0 && sine->inBusChannels.empty(),
                              "...and no audio input bus (scanner v3)" );
            }
            // Proposal 55 AC1.6: the scanner (version 3) records INPUT buses,
            // and TestSplit's aux output is the second output bus.
            if( audio::check( split != nullptr, "TestSplit was scanned" ) ) {
                audio::check( split->nOutBuses == 2 && split->outBusChannels.size() == 2 &&
                                  split->outBusChannels[0] == 2 &&
                                  split->outBusChannels[1] == 2,
                              "...with its stereo main AND stereo aux output bus" );
                audio::check( split->nInBuses == 1 && split->inBusChannels.size() == 1 &&
                                  split->inBusChannels[0] == 2,
                              "...and its one stereo input bus" );
            }
            if( v3 )
                audio::check( v3->nInBuses == 1 && v3->inBusChannels.size() == 1 &&
                                  v3->inBusChannels[0] == 2,
                              "the gain effect records one stereo input bus" );

            reg.rescan( false );
            audio::check( reg.scanStats().modulesProbed == 0,
                          "the second scan serves the .vst3 from cache" );
            audio::check( reg.scanStats().modulesCached == 1,
                          "...and counts it as cached" );

            // The version-2 fields must survive the JSON round trip, or a
            // cached instrument would come back looking like an effect.
            // reg.plugins() returns BY VALUE: hold the vector, or the pointers
            // below dangle into a destroyed temporary (proposal 55 M1 found the
            // cachedSplit read returning garbage that way; this one had the
            // same shape and passed by luck).
            const std::vector<twPluginDescriptor> cachedAll = reg.plugins();
            const twPluginDescriptor *cachedSine = nullptr;
            for( const twPluginDescriptor &d : cachedAll )
                if( d.name == "TW Test VST3 Sine" ) cachedSine = &d;
            if( audio::check( cachedSine != nullptr, "the cached instrument is back" ) ) {
                audio::check( cachedSine->isInstrument && cachedSine->acceptsNotes &&
                                  cachedSine->eventPortsIn == 1 &&
                                  cachedSine->nOutBuses == 1,
                              "the scanner-v2 fields round-trip through plugincache.json" );
            }
            const twPluginDescriptor *cachedSplit = nullptr;
            for( const twPluginDescriptor &d : cachedAll )
                if( d.name == "TW Test VST3 Split" ) cachedSplit = &d;
            if( audio::check( cachedSplit != nullptr, "the cached TestSplit is back" ) ) {
                std::cout << "       cached TestSplit: nInBuses=" << cachedSplit->nInBuses
                          << " inBusChannels=" << cachedSplit->inBusChannels.size()
                          << " nOutBuses=" << cachedSplit->nOutBuses
                          << " outBusChannels=" << cachedSplit->outBusChannels.size()
                          << std::endl;
                audio::check( cachedSplit->nInBuses == 1 &&
                                  cachedSplit->inBusChannels.size() == 1 &&
                                  cachedSplit->inBusChannels[0] == 2,
                              "the scanner-v3 INPUT bus fields round-trip through the cache" );
                audio::check( cachedSplit->nOutBuses == 2 &&
                                  cachedSplit->outBusChannels.size() == 2,
                              "...and both output buses do" );
            }
        }
    }

    // ---- 9b: a macOS .vst3 BUNDLE loads (fix/mac-vst3-loading) -------------
    //
    // The section above uses the FLAT fixture — a dylib renamed .vst3 — and
    // that is the ONE shape for which passing null to bundleEntry is correct.
    // Every .vst3 a mac user installs is a BUNDLE, whose bundleEntry takes a
    // CFBundleRef the plugin CFRetains on sight, so the loader has to open the
    // .vst3 as a CFBundle and hand over the real reference. It used to pass
    // null with a comment claiming plugins "use it only for resource lookup";
    // measured, that segfaults inside the plugin, three frames deep:
    //
    //   frame #0: CoreFoundation`CFRetain + 24    EXC_BAD_ACCESS
    //   frame #1: NassauEQ`bundleEntry + 52
    //   frame #2: twVst3Module::load()
    //
    // twtestvst3bundle is the same fixture laid out as a bundle and built with
    // TWTEST_REQUIRE_BUNDLE, so its bundleEntry REFUSES a null or non-CFBundle
    // argument instead of crashing on it — a clean failure a test can assert.
    // Pre-fix this section reports 0 classes; post-fix it reports the same two
    // the flat fixture yields, through the production scanner.
#ifdef TW_TESTVST3_BUNDLE_PATH
    std::cout << "=== .vst3 macOS BUNDLE load ===" << std::endl;
    {
        const QString bDir   = QDir( root ).filePath( "vst3bundle" );
        const QString bCache = QDir( root ).filePath( "plugincache_vst3bundle.json" );
        QDir().mkpath( bDir );

        // A bundle is a DIRECTORY, so this is a recursive copy rather than the
        // QFile::copy the flat fixture needs. Copied (not scanned in place) for
        // the same reason the flat one is: the scan tree must hold exactly the
        // modules this section asserts a count over.
        const QString src = QString( TW_TESTVST3_BUNDLE_PATH );
        const QString dst = QDir( bDir ).filePath( "testbundle.vst3" );
        bool copied = QDir().mkpath( dst + "/Contents/MacOS" );
        copied = copied && QFile::copy( src + "/Contents/Info.plist",
                                        dst + "/Contents/Info.plist" );
        copied = copied && QFile::copy( src + "/Contents/MacOS/twtestvst3bundle",
                                        dst + "/Contents/MacOS/testbundle" );

        if( audio::check( copied, "copied the twtestvst3 BUNDLE fixture into a scan tree" ) ) {
            twPluginRegistry reg;
            reg.setSearchPaths( { bDir.toStdString() } );
            reg.setCachePath( bCache.toStdString() );
            // OUT OF PROCESS, deliberately, unlike section 9 above: this
            // fixture PRINTS to stdout from its module initialiser, and stdout
            // is the channel the probe's JSON result travels on. That makes
            // this one section gate both halves of the macOS VST3 fix — the
            // CFBundleRef, and the framing that keeps a chatty plugin from
            // corrupting its own scan result.
#ifdef TW_PLUGINPROBE_PATH
            reg.setProbeExecutable( TW_PLUGINPROBE_PATH );
#endif
            reg.rescan( false );

            const twPluginScanStats s = reg.scanStats();
            std::cout << "       bundle: " << audio::statsLine( s ) << std::endl;
            audio::check( s.modulesFound == 1, "the scanner reports the .vst3 BUNDLE" );
            audio::check( s.modulesProbed == 1, "...and probes it" );

            // THE ASSERTION THAT BITES. With bundleEntry refused, the module
            // yields no classes at all — the factory is never reached.
            int nVst3 = 0;
            for( const twPluginDescriptor &d : reg.plugins() )
                if( d.format == "vst3" ) ++nVst3;
            audio::check( nVst3 == 3,
                          "all three classes came out of a BUNDLE probed out of process, so "
                          "bundleEntry got a real CFBundleRef AND the plugin's stdout "
                          "noise did not corrupt the result" );
        }
    }
#endif
#else
    std::cout << "  note this build has no VST3 support; .vst3 discovery is skipped"
              << std::endl;
#endif

    // ---- 10: a STOPPED scan leaves the registry usable ---------------------
    //
    // Stopping exists so that shutdown never has to wait out a full re-probe
    // (CONTRACT invariants 36 and 43). Three properties have to hold together:
    // the cache it writes is VALID (invariant 36 keeps what was learned, so a
    // short run still converges), a module that was interrupted MID-PROBE gets
    // no record at all -- least of all a sticky failure for a plugin that was
    // never judged -- and a later scan behaves exactly as if the stopped one
    // had never run.
    //
    // The stop is issued from the PROGRESS CALLBACK, which the scan invokes on
    // its OWN thread once per module. That is what makes it land deterministically
    // mid-probe of module 0; a stop fired from this thread right after
    // rescanAsync() would be a race with a scan of two tiny modules. It is also
    // why requestStopScan() exists separately from stopScan(): the joining one,
    // called from the worker, would wait for itself.
    std::cout << "=== stopping a scan mid-probe ===" << std::endl;
    {
        const QString stopCache = QDir( root ).filePath( "plugincache_stop.json" );
        twPluginRegistry reg;
        reg.setSearchPaths( { modDir.toStdString() } );
        reg.setCachePath( stopCache.toStdString() );
        reg.setScanProgress(
            [&reg]( const twPluginScanStats & ) { reg.requestStopScan(); } );

        audio::check( reg.rescanAsync( false ), "rescanAsync started a scan to stop" );
        audio::check( reg.waitForScan( 30000 ),
                      "the stopped scan joined well inside the bound" );
        audio::check( !reg.isScanning(), "...and left isScanning() false" );

        // The file it wrote is VALID JSON, and it holds no record for the module
        // whose probe was interrupted.
        //
        // Asserted with QJsonDocument rather than loadPluginScanCache(), because
        // that one answers false for an EMPTY table -- and empty is exactly what
        // a stop at the first module legitimately produces on a cold cache: no
        // module probed, and nothing to carry forward. The property under test is
        // "not corrupt", not "non-empty".
        std::map<std::string, twPluginModuleRecord> partial;
        if( QFileInfo::exists( stopCache ) ) {
            QFile f( stopCache );
            audio::check( f.open( QIODevice::ReadOnly ),
                          "the cache a stopped scan wrote is readable" );
            QJsonParseError perr{};
            const QJsonDocument doc = QJsonDocument::fromJson( f.readAll(), &perr );
            f.close();
            audio::check( perr.error == QJsonParseError::NoError && doc.isObject(),
                          "...and is valid JSON, not a truncated write" );
            loadPluginScanCache( stopCache.toStdString(),
                                 twPluginRegistry::kScannerVersion, partial );
        }
        bool inventedFailure = false;
        for( const auto &kv : partial )
            if( kv.second.status != twPluginModuleStatus::Ok ) inventedFailure = true;
        audio::check( !inventedFailure,
                      "an interrupted module is NOT recorded as a failure" );

        // And now the part that matters: the registry is not poisoned.
        reg.setScanProgress( nullptr );
        audio::check( reg.rescanAsync( false ), "a rescan after a stop starts" );
        audio::check( reg.waitForScan( 120000 ), "...and runs to completion" );
        const twPluginScanStats s = reg.scanStats();
        std::cout << "       after stop: " << audio::statsLine( s ) << std::endl;
        audio::check( s.modulesFound == expectFound,
                      "...seeing every module again" );
        audio::check( s.modulesProbed == expectFound,
                      "...probing every one of them (the stop cached nothing)" );
        if( haveFixture )
            audio::check( audio::hasUid( reg.plugins(), audio::kGainUid ),
                          "...and finding the plugin" );

        std::map<std::string, twPluginModuleRecord> table;
        audio::check( loadPluginScanCache( stopCache.toStdString(),
                                           twPluginRegistry::kScannerVersion, table ),
                      "the cache written after the stop parses" );
        audio::check( (int) table.size() == expectFound,
                      "...and has a record for every module" );
    }

    // ---- 11: the cache file name carries the scanner version ---------------
    std::cout << "=== version-scoped cache file name ===" << std::endl;
    {
        const std::string n = twPluginRegistry::cacheFileName();
        audio::check( n == "plugincache.v"
                              + std::to_string( twPluginRegistry::kScannerVersion )
                              + ".json",
                      "cacheFileName() spells the scanner version into the name" );
        audio::check( n.find( ".v" ) != std::string::npos,
                      "...so two builds at different versions cannot share one file" );
    }

    QDir( root ).removeRecursively();

    if( audio::gFailures ) {
        std::cerr << audio::gFailures << " check(s) FAILED" << std::endl;
        return 1;
    }
    std::cout << "all plugin scan checks passed" << std::endl;
    return 0;
}

// utf8_audio_path_test -- a WAV in a non-ASCII directory is written AND read
// back by the paths the test kit uses (QBX-151).
//
// Every audio assertion of a .qxa (assert-audio-length/-energy/-peak/
// -frequency, assert-channels-differ, assert-source-position, the live and
// record actions) reads its file through tw/analysis with a UTF-8 path, the
// QString::toStdString() of the run's output directory. tw/analysis opened it
// with a bare sf_open, which on Windows reads a narrow path in the ANSI code
// page: under a profile like C:\Users\Jörg the render was written (tw/sinks
// already widened its paths, QBX-145) and every assertion on it then failed to
// open it. Both sides now open through tw/core/twutf8path.h.
//
// So this writes a sine through createAudioFileWriter(WAV) -- SndfileWriter --
// into "ä_ñ_日本/tone_é.wav" (日本 is outside every ANSI code page, so no
// lucky round trip through cp1252 can pass it), checks the file exists under
// exactly that name and nothing else was created beside it, and reads it back
// through every entry point of tw/analysis that opens a file: all six opens.
//
// On Linux and macOS a narrow path is UTF-8 already, so this passes with or
// without the fix there; the failure it pins is a Windows one, where the
// filesystem checks go through std::filesystem's wide API.

#include "tw/analysis/audio_analysis.h"
#include "tw/sinks/audio_file_writer.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

int failures = 0;

void check( bool ok, const std::string &what, const std::string &detail = std::string() )
{
    std::printf( "%s %s%s%s\n", ok ? "ok  " : "FAIL", what.c_str(),
                 detail.empty() ? "" : "  -- ", detail.c_str() );
    if( !ok ) ++failures;
}

const double kPi = 3.14159265358979323846;

// UTF-8 spelled as bytes, so the source encoding the compiler assumes cannot
// change what is tested: "ä_ñ_日本" and "tone_é.wav".
const char *const kDirUtf8  = "qbx151_\xC3\xA4_\xC3\xB1_\xE6\x97\xA5\xE6\x9C\xAC";
const char *const kFileUtf8 = "tone_\xC3\xA9.wav";

}  // namespace

int main()
{
    const std::uint32_t rate = 48000;
    const unsigned      channels = 2;
    const std::size_t   frames = rate;       // one second
    const double        hz = 440.0;
    const float         amp = 0.5f;

    // The directory, created and later removed through std::filesystem, whose
    // u8path() is the wide API on Windows: it names what the user would see.
    const fs::path dir = fs::current_path() / fs::u8path( kDirUtf8 );
    std::error_code ec;
    fs::remove_all( dir, ec );
    fs::create_directories( dir, ec );
    check( !ec && fs::is_directory( dir ), "create the non-ASCII directory", ec.message() );

    // What the engine is handed: UTF-8, as QString::toStdString() gives it.
    const std::string path = ( dir / fs::u8path( kFileUtf8 ) ).u8string();

    // --- write through SndfileWriter ----------------------------------------
    {
        auto w = audio::createAudioFileWriter( audio::AudioFormat::WAV );
        audio::AudioFileConfig cfg;
        cfg.sampleRate = rate;
        cfg.channels = channels;
        const bool opened = w && w->open( path, cfg );
        check( opened, "SndfileWriter opens the UTF-8 path", w ? w->errorMessage() : "" );
        if( opened ) {
            std::vector<float> s( frames * channels );
            for( std::size_t i = 0; i < frames; ++i ) {
                const float v = amp * (float)std::sin( 2.0 * kPi * hz * (double)i / rate );
                for( unsigned c = 0; c < channels; ++c ) s[i * channels + c] = v;
            }
            check( w->write( s.data(), frames ), "write one second", w->errorMessage() );
            check( w->close(), "close", w->errorMessage() );
        }
    }

    // --- it is where the user would look, and nowhere else -------------------
    const fs::path expected = dir / fs::u8path( kFileUtf8 );
    check( fs::is_regular_file( expected, ec ), "the file exists under its UTF-8 name" );
    int entries = 0;
    for( const auto &e : fs::directory_iterator( dir, ec ) ) { (void)e; ++entries; }
    check( entries == 1, "nothing else was created in the directory",
           std::to_string( entries ) + " entries" );

    // --- read back through every open in tw/analysis -------------------------
    std::string err;

    // readAudioFileInfo
    audio::AudioFileInfo info{};
    const bool infoOk = audio::readAudioFileInfo( path, info, err );
    check( infoOk, "readAudioFileInfo opens it", err );
    check( infoOk && info.frameCount == (int64_t)frames && info.channelCount == (int)channels
               && info.sampleRate == (int)rate,
           "readAudioFileInfo: 48000 frames, 2 channels, 48 kHz",
           std::to_string( info.frameCount ) + " / " + std::to_string( info.channelCount )
               + " / " + std::to_string( info.sampleRate ) );

    // analyzeWavFile (= analyzeWavFileRegion): the energy of a 0.5 sine is
    // 0.5 / sqrt(2) = 0.35355; 16-bit PCM moves it by far less than 1%.
    err.clear();
    const audio::AcousticMetrics m = audio::analyzeWavFile( path, err, -1 );
    const double expectRms = amp / std::sqrt( 2.0 );
    check( err.empty() && std::fabs( m.rmsEnergy - expectRms ) < 0.01 * expectRms,
           "analyzeWavFile: RMS of the sine",
           err.empty() ? "rms=" + std::to_string( m.rmsEnergy ) : err );

    // compareWavChannels: both channels carry the same sine.
    err.clear();
    double rmsA = 0, rmsB = 0, rmsDiff = 1;
    const bool cmpOk = audio::compareWavChannels( path, 0, -1, 0, 1, rmsA, rmsB, rmsDiff, err );
    check( cmpOk && rmsA > 0.3 && rmsB > 0.3 && rmsDiff < 1e-6,
           "compareWavChannels opens it: equal channels", err );

    // estimateFundamental
    err.clear();
    const double f0 = audio::estimateFundamental( path, 0, -1, 0, err );
    check( err.empty() && std::fabs( f0 - hz ) < 1.0, "estimateFundamental: 440 Hz",
           err.empty() ? "f0=" + std::to_string( f0 ) : err );

    // readAudioRegion (findOnsetFrame and estimatePeriodFrames read through it)
    err.clear();
    std::vector<float> pcm;
    int regionRate = 0;
    const bool regionOk = audio::readAudioRegion( path, 0, -1, 0, pcm, regionRate, err );
    check( regionOk && pcm.size() == frames && regionRate == (int)rate,
           "readAudioRegion opens it: every frame", err );

    // decodePositionAt: a sine carries no position code, so only the OPEN is
    // asked about -- it reports why it failed, and an open failure is the only
    // error a positive frame count inside the file can give.
    err.clear();
    (void)audio::decodePositionAt( path, 0, 4096, 0, err );
    check( err.empty(), "decodePositionAt opens it", err );

    fs::remove_all( dir, ec );

    std::printf( "\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures,
                 failures == 1 ? "" : "s" );
    return failures ? 1 : 0;
}

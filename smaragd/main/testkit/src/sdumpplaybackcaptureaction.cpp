#include "app/testkit/sdumpplaybackcaptureaction.h"

#include "app/actions/sactionregistry.h"
#include "app/shell/sapplication.h"

#include "tw/devices/capture_backend.h"
#include "tw/playback/twspeaker.h"
#include "tw/sinks/audio_file_writer.h"

#include <QDomElement>
#include <QDebug>

#include <QString>

#include <vector>

QStringList SDumpPlaybackCaptureAction::knownAttributes() const
{
    return {
        QStringLiteral("filename"),
        QStringLiteral("minFrames"),
        QStringLiteral("leadSilenceFrames"),
        QStringLiteral("stripLeadZeroBlocks"),
    };
}

SApplyResult SDumpPlaybackCaptureAction::apply(SProject * /*project*/)
{
    if (filename_.isEmpty()) {
        qWarning() << "dump-playback-capture: no filename given";
        return {false, nullptr};
    }
    // Same sanitisation as <screenshot>: the verb writes into the test output
    // directory and nowhere else.
    if (filename_.contains("/") || filename_.contains("\\") || filename_.contains("..")) {
        qWarning() << "dump-playback-capture: filename contains path separators:"
                   << filename_;
        return {false, nullptr};
    }

    SApplication &app = SApplication::app();
    const QString outputDir = app.testOutputDir();
    if (outputDir.isEmpty()) {
        qWarning() << "dump-playback-capture: no test output directory configured";
        return {false, nullptr};
    }
    if (!app.ensureOutputDirExists()) {
        qWarning() << "dump-playback-capture: failed to create output directory:"
                   << outputDir;
        return {false, nullptr};
    }

    std::shared_ptr<twSpeaker> speaker = app.getSpeaker();
    audio::AudioBackend *backend = speaker ? speaker->getBackend() : nullptr;
    if (!backend) {
        qWarning() << "dump-playback-capture: no audio backend";
        return {false, nullptr};
    }

    audio::CaptureBackend *capture = dynamic_cast<audio::CaptureBackend *>(backend);
    if (!capture) {
        qWarning() << "dump-playback-capture: the active audio backend is"
                   << backend->name()
                   << "- this verb needs the capture backend. A headless"
                   << "(--test-case) run selects it by default; otherwise set"
                   << "SMARAGD_AUDIO_BACKEND=capture.";
        return {false, nullptr};
    }

    const audio::CaptureBackend::CaptureBuffer buf = capture->capturedAudio();
    // The block boundaries, as the pump delivered them. Only stripLeadZeroBlocks
    // reads them; fetched here, next to the samples, so the two describe the
    // same recording (playback has stopped by the time a case dumps).
    const std::vector<audio::CaptureBackend::BlockStamp> blockLog =
        capture->capturedBlockLog();
    const qint64 frames = (qint64) buf.frames();

    if (buf.droppedFrames > 0) {
        qWarning() << "dump-playback-capture: the recording is TRUNCATED —"
                   << (qulonglong) buf.droppedFrames
                   << "frames were dropped at the capture cap";
        return {false, nullptr};
    }
    if (frames <= 0) {
        qWarning() << "dump-playback-capture: nothing was captured. Playback"
                   << "either never started or produced no callbacks.";
        return {false, nullptr};
    }
    if (frames < minFrames_) {
        qWarning() << "dump-playback-capture: captured only" << frames
                   << "frames, expected at least" << minFrames_;
        return {false, nullptr};
    }

    // TEST-ONLY HEAD NORMALISATION (QBX-168). Everything above has judged the
    // REAL recording; from here on the file may deliberately differ from it.
    //
    // stripLeadZeroBlocks drops the recording's LEADING ALL-ZERO BLOCKS, so a
    // `leadSilenceFrames` injection after it yields a file whose lead is exactly
    // what was injected, whether or not the box slipped. A BLOCK is one entry of
    // the capture's own block log (one pump callback: 1024 frames headless).
    // ALL-ZERO means every sample of every channel of that block compares equal
    // to 0.0f - so +0.0 and -0.0 count, and nothing else does: not a denormal,
    // not a NaN, not a dither bit. The strip walks from capture frame 0 and stops
    // at the first block holding any other value, so it can only ever remove the
    // engine's graceful-degradation silence (an exact zero-fill) and never
    // material, however quiet. A recording that is all-zero blocks is REFUSED:
    // stripping it would leave nothing, and a silent capture is a broken
    // transport, not a slip. The count is logged at WARNING, always, including
    // 0, so a case can assert the strip ran and how much it took.
    const std::size_t ch = (std::size_t) buf.channels;
    qint64 strippedBlocks = 0;
    qint64 strippedFrames = 0;
    if (stripLeadZeroBlocks_) {
        for (std::size_t i = 0; i < blockLog.size(); ++i) {
            const qint64 b0 = (qint64) blockLog[i].firstFrame;
            if (b0 != strippedFrames) break;  // a gap in the log: stop, never guess
            qint64 b1 = (i + 1 < blockLog.size())
                            ? (qint64) blockLog[i + 1].firstFrame : frames;
            if (b1 > frames) b1 = frames;
            if (b1 <= b0) break;
            bool allZero = true;
            for (std::size_t s = (std::size_t) b0 * ch;
                 s < (std::size_t) b1 * ch; ++s) {
                if (!(buf.samples[s] == 0.0f)) { allZero = false; break; }
            }
            if (!allZero) break;
            ++strippedBlocks;
            strippedFrames = b1;
        }
        if (strippedFrames >= frames) {
            qWarning() << "dump-playback-capture: stripLeadZeroBlocks found"
                       << "nothing but all-zero blocks in" << frames
                       << "captured frames - a silent capture, not a slip";
            return {false, nullptr};
        }
        qWarning().noquote()
            << QString("dump-playback-capture: stripped %1 leading all-zero "
                       "block(s), %2 frames, from %3 (stripLeadZeroBlocks, "
                       "QBX-168)")
                   .arg(strippedBlocks).arg(strippedFrames).arg(filename_);
    }

    // TEST-ONLY FAULT INJECTION (QBX-222). Announced at WARNING level, and the
    // frame count written out is reported separately from the frames captured.
    const float *samples = buf.samples.data() + (std::size_t) strippedFrames * ch;
    qint64       outFrames = frames - strippedFrames;
    std::vector<float> doctored;
    if (leadSilenceFrames_ > 0) {
        const qint64 lead = leadSilenceFrames_;
        doctored.assign((std::size_t) (lead * (qint64) buf.channels), 0.0f);
        doctored.insert(doctored.end(),
                        buf.samples.begin() + (std::ptrdiff_t) (strippedFrames * (qint64) ch),
                        buf.samples.end());
        samples   = doctored.data();
        outFrames = (frames - strippedFrames) + lead;
        qWarning() << "dump-playback-capture: INJECTING" << lead
                   << "frames of leading silence into" << filename_
                   << "- this file is DELIBERATELY not what was captured"
                   << "(leadSilenceFrames, QBX-222). Captured" << frames
                   << "frames; writing" << outFrames;
    }

    audio::AudioFileConfig cfg;
    cfg.sampleRate = buf.sampleRate;
    cfg.channels   = buf.channels;
    cfg.sampleType = twSampleType::Int16;

    // The SAME writer the render path uses (16-bit PCM WAV), so a captured
    // playback and a render of the same material are comparable files rather
    // than two spellings of one idea.
    std::unique_ptr<audio::AudioFileWriter> writer =
        audio::createAudioFileWriter(audio::AudioFormat::WAV);
    if (!writer) {
        qWarning() << "dump-playback-capture: could not create a WAV writer";
        return {false, nullptr};
    }

    const QString fullPath = outputDir + "/" + filename_;
    if (!writer->open(fullPath.toStdString(), cfg)) {
        qWarning() << "dump-playback-capture: failed to open" << fullPath
                   << ":" << writer->errorMessage();
        return {false, nullptr};
    }
    if (!writer->write(samples, (std::size_t) outFrames)) {
        qWarning() << "dump-playback-capture: failed to write" << fullPath
                   << ":" << writer->errorMessage();
        writer->close();
        return {false, nullptr};
    }
    if (!writer->close()) {
        qWarning() << "dump-playback-capture: failed to close" << fullPath
                   << ":" << writer->errorMessage();
        return {false, nullptr};
    }

    qDebug() << "dump-playback-capture: wrote" << outFrames << "frames ("
             << (double) outFrames / (double) (buf.sampleRate ? buf.sampleRate : 1)
             << "s," << buf.channels << "ch @" << buf.sampleRate << "Hz) to"
             << fullPath;
    return {true, nullptr};  // Not undoable: it produces an artifact.
}

void SDumpPlaybackCaptureAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("filename", filename_);
    if (minFrames_ > 0) {
        elem.setAttribute("minFrames", QString::number(minFrames_));
    }
    if (leadSilenceFrames_ > 0) {
        elem.setAttribute("leadSilenceFrames", QString::number(leadSilenceFrames_));
    }
    if (stripLeadZeroBlocks_) {
        elem.setAttribute("stripLeadZeroBlocks", "1");
    }
}

bool SDumpPlaybackCaptureAction::readXml(const QDomElement &elem, int /*version*/)
{
    // An empty filename is reported by apply(), not here: a readXml that fails
    // makes the verb undeserializable and breaks the round-trip audit.
    filename_  = elem.attribute("filename", "");
    minFrames_ = elem.attribute("minFrames", "0").toLongLong();
    leadSilenceFrames_ = elem.attribute("leadSilenceFrames", "0").toLongLong();
    const QString strip = elem.attribute("stripLeadZeroBlocks", "0");
    stripLeadZeroBlocks_ = (strip == "1" || strip == "true");
    return true;
}

static const bool s_reg_dump_playback_capture = (
    SActionRegistry::instance().registerType(
        QStringLiteral("dump-playback-capture"),
        []{ return new SDumpPlaybackCaptureAction; }
    ), true
);

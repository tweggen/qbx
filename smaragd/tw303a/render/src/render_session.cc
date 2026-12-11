#include "tw/render/render_session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "tw/graph/twcomponent.h"
#include "tw/schedule/capture_revalidator.h"   // Stage 4: watermark demands
#include "tw/sources/twresampler.h"
#include "tw/core/twlog.h"
#include "tw/core/twqtfree.h"

namespace audio {

// Forwarder to the sinks-level probe declared in tw/sinks/audio_file_writer.h.
// It exists so the APP can ask without including tw/sinks, which
// check_layering.py does not permit it to do -- see render_session.h.
bool mp3ExportAvailable(std::uint32_t sampleRate, std::uint32_t channels,
                        std::string *reason) {
    return mp3EncoderAvailable(sampleRate, channels, reason);
}

RenderSession::RenderSession() {}

RenderSession::~RenderSession() {
    // CRITICAL: Always join the thread if it exists, regardless of running_ state.
    // running_ is set to false at the END of renderThreadMain(), so it can be false
    // while the thread is still technically alive and joinable. Failing to join
    // before destroying the std::thread object causes a crash/abort.
    if (renderThread_ && renderThread_->joinable()) {
        requestCancel();
        renderThread_->join();
    }
}

bool RenderSession::start(std::shared_ptr<twComponent> synthOutput, const RenderParams &params,
                           std::uint32_t sampleRate) {
    if (running_) {
        lastError_ = "Render already in progress";
        return false;
    }

    // Ensure previous render thread is fully cleaned up before starting a new one
    if (renderThread_ && renderThread_->joinable()) {
        renderThread_->join();
        renderThread_.reset();
    }

    if (!synthOutput) {
        lastError_ = "No synth output component";
        return false;
    }

    if (params.outputPath.empty()) {
        lastError_ = "Output path not specified";
        return false;
    }

    // An INVERTED range is an error; an EMPTY one is not. A project with no
    // content has a zero-length arrangement, and the honest render of it is a
    // valid, well-formed, zero-frame file — which is what falling through here
    // produces (the writer opens, writes its header, and closes with 0 frames).
    // Rejecting it instead used to make SRenderAction report SUCCESS with no
    // file on disk at all, because startRender()'s failure was not propagated
    // then (it is since QBX-145).
    if (params.endTimeSec < params.startTimeSec) {
        lastError_ = "Invalid time range";
        return false;
    }

    synthOutput_ = synthOutput;
    params_ = params;
    sampleRate_ = sampleRate;

    // PROPOSAL 60 D11 (M4, QBX-409): THE ROOT IS READ AHEAD BY ITS PATH
    // LATENCY. Every sum below the root is aligned (D1), so the root's output
    // is the timeline delayed by path(root); reading it at P + path(root)
    // starts the file aligned at frame 0. The path is PUBLISHED here, on the
    // caller's (main) thread and before the render thread exists, by the same
    // walk the app runs after an edit: it re-reads every slot's cached latency,
    // publishes path and align, and stales whatever a moved value changes, so
    // the render can never read pages aligned for a latency the cache no
    // longer holds. With every latency 0 it publishes 0 and moves nothing.
    readAhead_ = (offset_t) twComponent::publishPathLatency(synthOutput_);
    if (readAhead_ > 0) {
        TW_LOGI( "render", "[RenderSession] PDC: the root's path latency is %lld frames; "
                           "the render reads it that far ahead (proposal 60 D11)",
                 (long long) readAhead_ );
    }

    // Calculate total samples to render. ROUND, do not truncate: the extent now
    // comes from a frame count divided by the sample rate, and a ratio that is
    // not exactly representable (190001/48000, say) truncates one frame short of
    // the arrangement. Rounding is a no-op for the exact values (a whole number
    // of seconds) the existing callers pass.
    double durationSec = params_.endTimeSec - params_.startTimeSec;
    if (durationSec < 0.0) durationSec = 0.0;
    totalSamples_ = static_cast<std::size_t>(
        std::llround(durationSec * static_cast<double>(sampleRate_)));

    // Calculate start offset in samples
    startOffsetSamples_ = static_cast<std::size_t>(
        std::llround(params_.startTimeSec * static_cast<double>(sampleRate_)));

    // Create writer for the selected format
    writer_ = writerFactory_ ? writerFactory_(params_.format)
                             : createAudioFileWriter(params_.format);
    if (!writer_) {
        lastError_ = "Unsupported audio format";
        return false;
    }

    // WIDTH (proposal 36 B5). This used to be `config.channels = 2;` with the
    // graph's mono page duplicated into both channels. The file now carries the
    // project's channels: params.channels when a caller pinned one, otherwise —
    // and normally — the root component's declared width, which SStdMixer takes
    // from SProject::channels(). Deriving it is what makes AC B5.3 ("a
    // 6-channel project renders a 6-channel file") true by construction rather
    // than by a number copied at the UI.
    {
        const idx_t graphWidth = synthOutput_->getOutputChannels();
        unsigned resolved = (params_.channels > 0)
                              ? (unsigned) params_.channels
                              : (unsigned) ((graphWidth > 0) ? graphWidth : 1);
        if (resolved == 0) resolved = 1;
        renderChannels_ = resolved;
        if (params_.channels > 0 && (idx_t) params_.channels != graphWidth) {
            TW_LOGW( "render", "[RenderSession] requested %d channels but the graph declares %d;"
                               " the file gets %u (narrower channels are clamped, wider ones dropped)",
                     params_.channels, (int) graphWidth, renderChannels_ );
        }
    }

    // Open file
    AudioFileConfig config;
    config.sampleRate = sampleRate_;
    config.channels = renderChannels_;
    config.sampleType = twSampleType::Float32;

    // Before open(): the writers configure their encoder from it there (MP3's
    // bitrate cannot change once LAME has seen data). What the number means
    // per format is on RenderParams::quality.
    writer_->setQuality(params_.quality);

    if (!writer_->open(params_.outputPath, config)) {
        lastError_ = std::string("Failed to open output file: ") + writer_->errorMessage();
        writer_.reset();
        return false;
    }

    // Start render thread
    // running_ goes true HERE, on the caller's thread and before the thread
    // exists, so a poller that starts after start() returned true can never
    // see "not running" before the render has even begun.
    samplesWritten_ = 0;
    cancelRequested_ = false;
    lastSuccess_ = false;
    running_ = true;

    try {
        renderThread_ = std::make_unique<std::thread>([this] { renderThreadMain(); });
    } catch (const std::exception &e) {
        running_ = false;
        lastError_ = std::string("Failed to start render thread: ") + e.what();
        writer_->close();
        writer_.reset();
        return false;
    }

    return true;
}

void RenderSession::requestCancel() {
    cancelRequested_ = true;
}

bool RenderSession::isRunning() const {
    return running_;
}

std::size_t RenderSession::samplesWritten() const {
    return samplesWritten_;
}

std::size_t RenderSession::totalSamples() const {
    return totalSamples_;
}

const char *RenderSession::errorMessage() const {
    return lastError_.c_str();
}

bool RenderSession::lastSuccess() const {
    return lastSuccess_;
}

void RenderSession::renderThreadMain() {
    // A raw std::thread: Qt-free by THREADING rule 1, checkable under
    // watch-qt-free / assert-qt-free (QBX-305) for everything the render thread, its onPosition/onComplete callbacks included runs.
    twQtFreeScope qtFree;
    bool success = true;
    std::string errorMsg;

    TW_LOGI( "render", "[RenderSession] Starting render. Total samples: %zu, Sample rate: %u, Start offset: %zu",
            totalSamples_, sampleRate_, startOffsetSamples_ );

    try {
        TW_LOGI( "render", "[RenderSession] Starting unified render via AudioEngine + FileSink" );
        TW_LOGD( "render", "[RenderSession] Range: %.2f - %.2f seconds (%zu samples)",
                params_.startTimeSec, params_.endTimeSec, totalSamples_ );

        // Phase 3: Sequential rendering via freezePage() (no seekTo)
        // Strategy: Use freezePage() to render sequentially, eliminating seekTo() state corruption
        // freezePage() manages state reset/restore internally, enabling correct sequential DSP

        // Reset component to start of render range
        synthOutput_->reset();
        if (onPosition) onPosition(startOffsetSamples_);

        // Create FileSink for buffered file output with futures-based waiting
        fileSink_ = std::make_unique<FileSink>(writer_.get());

        std::size_t samplesWrittenVal = 0;

        // Render loop: sequentially freeze pages from synth output
        // freezePage() orchestrates reset/restore/render/capture without seekTo()
        const std::size_t BLOCK_SIZE = 2048;
        // Phase 5 Gap 11: Use unified page size constant
        // FRAMES, not bytes — twOutputPage::PAGE_SIZE is the page's size in
        // BYTES and this arithmetic is all positions. The value was right and
        // the NAME was one identifier away from the units bug that really did
        // land in releaseOldPages. twOutputPage::FRAME_CAPACITY is the same
        // value spelled unambiguously.
        const uint64_t PAGE_FRAMES = (uint64_t) twOutputPage::FRAME_CAPACITY;

        // One interleaved block, sized for the file's width.
        const std::size_t nCh = (std::size_t) renderChannels_;
        std::vector<float> block(BLOCK_SIZE * nCh);
        std::shared_ptr<twOutputPage> prevPage;

        // Proposal 19 dataflow stage 4: as a watermark consumer the render
        // demands pages ONE AT A TIME, strictly sequentially (the per-page
        // wait in the loop below). Within each page the scheduler still
        // parallelizes across the graph (a page's trackmix/reader/chain nodes
        // run concurrently on the pool), but pages of one component execute in
        // position order — the legacy cadence.
        //
        // Deliberately NO full-range look-ahead demand: non-caching components
        // (twTrackMix mints a fresh page every freeze) would be re-rendered by
        // a later per-page demand OUT OF POSITION ORDER against the full
        // demand's in-order chain, racing their internal per-clip state
        // (clip.previousPage) — observed as a nondeterministically missing
        // track contribution in the goldens. Cross-page pipelining can return
        // once node results are the cache for non-caching components too.
        uint64_t awaitedPage = (uint64_t)-1;

        // Wall clock for the render loop only — not the writer open, not the
        // flush, not the file close. It is the closest thing this process has to
        // "how long did freezing this arrangement take", because the loop is a
        // sequence of blocking waits on scheduler-frozen pages and nothing else.
        // INFO rather than DEBUG deliberately: a debug-level run pays for its own
        // logging, so a timing number that can only be read at debug level is a
        // timing number of the logger. Proposal 36 B9.2 measures with it.
        const auto renderLoopT0 = std::chrono::steady_clock::now();

        while (!cancelRequested_ && samplesWrittenVal < totalSamples_) {
            // Current position in component graph samples. The render range may
            // start mid-project (marked in/out range), so the graph position is
            // the range start plus what we've written so far — not just the
            // written count (that rendered the wrong region for ranges > 0).
            // D11 (M4): the graph is read path(root) ahead of the file
            // position, so file frame t is the root's frame t + path(root).
            uint64_t currentPos = startOffsetSamples_ + samplesWrittenVal
                                + (uint64_t) readAhead_;
            offset_t pageStartPos = (currentPos / PAGE_FRAMES) * PAGE_FRAMES;

            // Stage 4: wait for the scheduler to have this page frozen — a
            // single-page demand that dedups onto the in-flight full-range
            // node. This is the pipeline's ONLY blocking point, at the edge:
            // the render observes pages, it no longer executes the graph.
            // The requestPage below is then a cache hit; if an edit landed in
            // between (or the demand was aborted by shutdown), it re-renders
            // synchronously — the unchanged legacy fallback.
            if (scheduler_ && pageStartPos != awaitedPage) {
                scheduler_->requestGraphPages(synthOutput_, pageStartPos, 1,
                                              /*priority*/ 8)->wait();
                awaitedPage = pageStartPos;

                // PRUNE THE TRAIL (proposal 36 §7 trap 12, wired at B9). A
                // render is the one consumer that is strictly sequential and
                // never looks back, and it is also the one that grows the
                // caches fastest: measured before this line existed, a single
                // 60-second render of the corpus left 681 pages resident and
                // released none of them — 357 MB at width 2 and 1.42 GB at
                // width 8, rising linearly with the duration rendered.
                //
                // KEEP_PAGES_BEHIND is a margin, not a guess about liveness.
                // Erasing an entry only drops one shared_ptr, so nothing in
                // flight can be freed by it; the reason to keep any at all is
                // the SAME-COMPONENT PREDECESSOR EDGE, which chains DSP state
                // from page N-1. One page back would be the letter of the
                // requirement; four is the margin, and it still bounds a render
                // of any length at five page positions' worth of cache.
                static constexpr uint64_t KEEP_PAGES_BEHIND = 4;
                if (pageStartPos > (offset_t)(KEEP_PAGES_BEHIND * PAGE_FRAMES)) {
                    const offset_t keepAfter =
                        pageStartPos - (offset_t)(KEEP_PAGES_BEHIND * PAGE_FRAMES);
                    // Proposal 40 M1b AC 3: a bounce prunes only ITS OWN
                    // track's chain, never the global walk — the global walk
                    // would prune a concurrently PLAYING graph's page trail
                    // at the bouncer's (unrelated) position. Empty scope
                    // (every non-bounce caller, including plain export) is
                    // the unchanged global behaviour.
                    if (!pruneScope_.empty()) {
                        for (auto &w : pruneScope_) {
                            if (auto c = w.lock()) c->releaseOldPages(keepAfter);
                        }
                    } else {
                        twComponent::releaseOldPagesGlobally(keepAfter);
                    }
                }
            }

            // Freeze this page sequentially (via requestPage, Phase 2a: dedups
            // against any concurrent revalidation of the same page).
            // prevPage is used for state resumption (page N resumes from page N-1)
            auto frozenPage = synthOutput_->requestPage(
                pageStartPos,
                nullptr,            // No pre-prepared input; renderFrames uses latches
                0,
                0,
                sampleRate_,
                prevPage            // Sequential state chain: page N resumes from page N-1
            );

            if (!frozenPage || frozenPage->validFrames == 0) {
                break;  // No more audio
            }

            // How many frames to extract from this frozen page
            std::size_t pageOffset = (currentPos % PAGE_FRAMES);
            std::size_t framesAvailable = frozenPage->validFrames - pageOffset;
            std::size_t toRender = std::min({
                BLOCK_SIZE,
                totalSamples_ - samplesWrittenVal,
                framesAvailable
            });

            if (toRender == 0) {
                prevPage = frozenPage;
                break;
            }

            // INTERLEAVE FROM ONE WIDE PAGE (proposal 36 B5). This used to read
            // channelPtr(0) and write it to both of two buffers — "Duplicate to
            // stereo (temporary; proper multi-channel TBD)". The page is planar
            // and carries its own width, so file channel c is page channel
            // twPageClampChannel(page, c): the §4.4 read clamp, which serves a
            // narrower page (a mono project rendered to a pinned wider file) on
            // every file channel and never reads out of bounds.
            for (std::size_t c = 0; c < nCh; ++c) {
                const idx_t src = twPageClampChannel(*frozenPage, (idx_t) c);
                const sample_t *pageData = frozenPage->channelPtr(src) + pageOffset;
                for (std::size_t i = 0; i < toRender; ++i) {
                    block[i * nCh + c] = pageData[i];
                }
            }

            // Write to sink — one block, not one call per frame. A false return
            // means a write to the FILE has already failed (FileSink keeps the
            // first failure, sticky): stop rendering pages nobody can write.
            // The failure is reported after flush() below.
            if (!fileSink_->writeFrames(block.data(), toRender, renderChannels_)) {
                break;
            }
            samplesWrittenVal += toRender;

            samplesWritten_.store(samplesWrittenVal);
            if (onPosition) onPosition(startOffsetSamples_ + samplesWrittenVal);

            // Progress every ~50ms
            if (samplesWrittenVal % std::max(1u, sampleRate_ / 20) == 0) {
                TW_LOGD( "render", "[RenderSession] Progress: %zu / %zu samples (sequential pages, no seekTo)",
                        samplesWrittenVal, totalSamples_ );
                if (onProgress) {
                    onProgress(samplesWrittenVal, totalSamples_);
                }
            }

            prevPage = frozenPage;
        }

        const long long renderLoopMs =
            (long long) std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - renderLoopT0 ).count();
        TW_LOGD( "render", "[RenderSession] Render loop complete. Frames: %zu", samplesWrittenVal );
        TW_LOGI( "render", "[RenderSession] Render loop wall clock: %lld ms for %zu frames x %d channels",
                 renderLoopMs, samplesWrittenVal, (int) renderChannels_ );

        // Flush any buffered frames (FileSink handles futures-based waiting)
        if (fileSink_) {
            fileSink_->flush();
        }

        // QBX-145: a failed write fails the render. FileSink used to discard
        // the writer's result, so a full disk left a truncated file behind a
        // render reported as successful. Checked AFTER flush(), because the
        // blocks still buffered are written there and can fail there too.
        if (fileSink_ && fileSink_->hasWriteError()) {
            success = false;
            errorMsg = "Failed to write output file: " + fileSink_->writeError();
            TW_LOGW( "render", "[RenderSession] %s", errorMsg.c_str() );
        } else if (cancelRequested_) {
            success = false;
            errorMsg = "Render cancelled";
        }

    } catch (const std::exception &e) {
        success = false;
        errorMsg = std::string("Render error: ") + e.what();
        TW_LOGD( "render", "[RenderSession] Exception: %s", errorMsg.c_str() );
    }

    // Close file and clean up. close() can fail too -- it is where libsndfile
    // flushes LAME and writes the MP3 Info frame, and where a WAV's header
    // gets its final sizes -- and a render whose file did not close is not a
    // success. The first error wins: a write failure is the cause, not this.
    if (writer_) {
        if (!writer_->close() && success) {
            success = false;
            errorMsg = std::string("Failed to finish output file: ") + writer_->errorMessage();
            TW_LOGW( "render", "[RenderSession] %s", errorMsg.c_str() );
        }
    }

    TW_LOGD( "render", "[RenderSession] Render complete. Success: %s",
            success ? "true" : "false" );

    // Emit completion callback BEFORE clearing running_: a consumer that polls
    // isRunning() (SRenderAction) must not observe completion until onComplete
    // has run, or it could start the next render while this one's teardown
    // (e.g. resuming background revalidation) is still pending. (Proposal 19
    // Phase 2b: the render-quiesce resume lives in onComplete.)
    if (onComplete) {
        TW_LOGD( "render", "[RenderSession] Calling onComplete callback" );
        onComplete(success, errorMsg.c_str());
    }

    lastError_ = errorMsg;
    lastSuccess_.store(success);
    running_ = false;
}

}  // namespace audio

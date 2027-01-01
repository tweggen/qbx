#include "tw/playback/audio_engine.h"

#include "tw/graph/twcomponent.h"
#include "tw/pages/tw_output_page.h"
#include "tw/graph/tw303aenv.h"
#include "tw/graph/tw_freeze_context.h"   // twRtThreadGuard (QBX-297)
#include "tw/core/twlog.h"
#include "tw/core/twqtfree.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

namespace audio {

AudioEngine::AudioEngine(std::shared_ptr<twComponent> synthOutput, uint32_t sampleRate)
    : synthOutput_(synthOutput),
      engineSampleRate_(sampleRate),
      currentPageStartPos_(0),
      pageFrameOffset_(0),
      rateRatio_(1.0)
{
    // Resamplers start in identity config (will be updated via configureResampling).
    // One per channel of whatever the graph declares; configureResampling() is
    // what re-sizes the vector if the project's width changed.
    resamplers_.resize(std::max<std::size_t>(1, graphChannels()));
    for (auto &r : resamplers_) {
        r.configure(sampleRate, sampleRate);
        r.reset();
    }
    passthrough_ = true;
    // No thread reads it yet; the fallback is resolved here once (QBX-287).
    rtFrozenRoot_.store(synthOutput_.get(), std::memory_order_relaxed);
}

std::size_t AudioEngine::graphChannels() const {
    if (!synthOutput_) return 1;
    const idx_t n = synthOutput_->getOutputChannels();
    return (n > 0) ? (std::size_t) n : (std::size_t) 1;
}

void AudioEngine::resetResamplers() {
    for (auto &r : resamplers_) r.reset();
}

void AudioEngine::ensureResampleBuffers(std::size_t channels, std::size_t frames) {
    if (channels == 0) channels = 1;
    if (resampleChannels_ >= channels && resampleStride_ >= frames) return;
    resampleChannels_ = std::max(resampleChannels_, channels);
    resampleStride_   = std::max(resampleStride_, frames);
    resampleBuf_.assign(resampleChannels_ * resampleStride_, 0.0f);
}

namespace {

// Every miss path in pullBlock() must leave EVERY destination buffer defined —
// a caller (the RT callback, a test) hands us scratch it has not cleared.
inline void zeroChannels(float* const* out, std::size_t nChannels,
                         std::size_t offset, std::size_t count) {
    for (std::size_t c = 0; c < nChannels; ++c) {
        if (out[c]) std::memset(out[c] + offset, 0, count * sizeof(float));
    }
}

}  // namespace

std::atomic<int> AudioEngine::destroyedOnRtThread_{0};
std::atomic<int> AudioEngine::destroyed_{0};

AudioEngine::~AudioEngine() {
    // QBX-297: an engine must never die on the RT callback -- this destructor
    // joins the readahead thread. twSpeaker publishes its engine so that the
    // callback never owns one; this counts the breach if that ever regresses.
    if (twRtThreadGuard::onRtThread())
        destroyedOnRtThread_.fetch_add(1, std::memory_order_relaxed);
    destroyed_.fetch_add(1, std::memory_order_relaxed);
    // Ensure read-ahead thread is stopped before destruction
    readaheadRunning_ = false;
    readaheadCv_.notify_all();
    if (readaheadThread_.joinable()) {
        readaheadThread_.join();
    }
}

// Pull nFrames into nChannels planar destination buffers.
//
// WIDTH (proposal 36 B5). This used to be pullBlock(outL, outR, n) — two named
// buffers, both fed from channelPtr(0), which is where playback's half of the
// mono sink lived. It now serves destination channel c from the frozen page's
// channel twPageClampChannel(page, c): the §4.4 read clamp, so a narrower page
// (a mono project, or a stale narrow page under proposal 16's fallback) plays
// on every destination channel exactly as before, and a wider one is read
// honestly. Nothing here decides how the destination channels map onto a DEVICE
// — that is twSpeaker's rule, next to the sample-rate mismatch it already owns.
length_t AudioEngine::pullBlock(float* const* outChannels, std::size_t nChannels,
                                length_t nFrames) {
    if (!outChannels || nChannels == 0) return 0;
    // QBX-397: the short-exit sites below overwrite this; a pull that serves
    // every frame ends on Full.
    lastPullExit_.store((std::uint8_t) PullExit::Other, std::memory_order_relaxed);
    servedSpanCount_ = 0;   // QBX-481: recorded by the passthrough batches below

    // THE ROOT, ONCE PER BLOCK (QBX-287). pullSeq_ goes odd BEFORE the read and
    // even again after the block's last use of it; setFrozenDemandRoot() waits
    // for that before dropping the root it replaced. Both are seq_cst so that
    // either the setter sees this block as in flight, or this read sees the
    // setter's new pointer -- never neither. A raw pointer, so this thread
    // never owns a root and can never be the one that destroys it.
    // The handshake itself is twRtQuiescence (QBX-297 factored it out; the
    // speaker publishes its engine to the callback the same way).
    twRtQuiescence::Block pullScope(pullSeq_);
    twComponent *const root = rtFrozenRoot_.load(std::memory_order_seq_cst);

    if (!root || nFrames == 0) {
        zeroChannels(outChannels, nChannels, 0, (std::size_t) nFrames);
        return 0;
    }

    // A page held from ANOTHER root is not this block's to serve: its epoch is
    // that root's, and the seek seam the setter raises may land a block later
    // than the pointer. Drop it here, so the order this thread observes the two
    // in cannot matter. The cursor is re-derived by updateFrozenPage().
    if (root != rtHeldRoot_) {
        // QBX-522: the page in hand outlives the re-root for one fade, read
        // at the read-ahead it was served with (the seek below may adopt
        // another).
        rerootOldPage_ = nullptr;
        rerootOldNext_ = nullptr;
        if (rtHeldRoot_ && currentFrozenPage_ && currentFrozenPage_->validAspects != 0) {
            rerootOldPage_ = currentFrozenPage_;
            rerootOldGen_  = currentFrozenPage_->generation.load();
            if (nextFrozenPage_ && nextFrozenRoot_ == rtHeldRoot_) {
                rerootOldNext_    = nextFrozenPage_;
                rerootOldNextGen_ = nextFrozenPage_->generation.load();
            }
            rerootOldReadAhead_ = readAhead_.load(std::memory_order_relaxed);
        }
        currentFrozenPage_ = nullptr;
        prevFrozenPage_ = nullptr;
        nextFrozenPage_ = nullptr;   // QBX-464: another root's page
        nextFrozenRoot_ = nullptr;
        pageFrameOffset_ = 0;
        cachedPageValidFrames_ = 0;
        rtHeldRoot_ = root;
        // QBX-325: a re-root may have handed this root's warmed pages over;
        // updateFrozenPage() takes them from there instead of looking them up
        // (property 8).
        rtHandoffActive_ = true;
    }

    // Adopt a pending live seek (requestSeek). We are the RT pull thread — the
    // sole writer of currentPos_ and the frozen-page cursor — so moving them
    // here races nothing. The readahead thread sees the currentPos_ jump on its
    // next tick and restarts its chain from the new position; until those pages
    // are frozen the pulls below simply underrun to silence for a moment.
    if (seekPending_.exchange(false, std::memory_order_acquire)) {
        // QBX-538: the ticket posted with the target, read under the pair's
        // sequence word. A second request writing while we read would pair
        // one seek's target with the other's ticket: that reading is called
        // untracked (0), and the live lane takes its fallback.
        const uint64_t s0 = seekSeq_.load(std::memory_order_acquire);
        const uint64_t seekAt = seekTarget_.load(std::memory_order_acquire);
        const uint64_t tk = seekTicket_.load(std::memory_order_acquire);
        const uint64_t s1 = seekSeq_.load(std::memory_order_acquire);
        adoptedSeekTicket_ = ((s0 & 1u) == 0 && s0 == s1) ? tk : 0;
        seekAdoptedInPull_ = true;
        // The target is TIMELINE; the seek ADOPTS the pending read-ahead with
        // it (proposal 60 M6), so the root is read at target + path(root).
        adoptReadAhead_();
        cancelFlipFade_();   // M8: a seek supersedes any crossfade in progress
        // M10: signed -- a position below 0 is a lead-in of silence.
        setRootReadPos_((int64_t) seekAt
                        + readAhead_.load(std::memory_order_relaxed));
        currentFrozenPage_ = nullptr;
        prevFrozenPage_ = nullptr;
        nextFrozenPage_ = nullptr;   // QBX-464
        pageFrameOffset_ = 0;
        cachedPageValidFrames_ = 0;
        resetResamplers();
        // QBX-325: the re-root's seek drops the page held above, so its
        // handoff must stay usable past it (property 8). Any seek may use an
        // armed handoff: only a CURRENT page covering the position is served.
        rtHandoffActive_ = true;
    }

    // PROPOSAL 60 M8: a pending read-ahead flip is made (or held) here, ONCE
    // per pull and before the first batch caches the position and the loop
    // bounds, so a flip always starts a pull's first frame.
    maybeFlipReadAhead_(root, passthrough_ ? (uint64_t) nFrames
                                           : (uint64_t) std::ceil(nFrames / rateRatio_) + 1);

    // Tier 1 Enhancement: Use frozen pages for state-continuous rendering
    // If resampling needed (engine rate != output rate), pull more frames and resample
    if (!passthrough_) {
        // Pull at engine rate, then resample to output rate
        // rateRatio_ = outputRate / inputRate (e.g., 44100/48000 = 0.9187)
        // We need more input frames when downsampling: inFrames = outFrames / rateRatio_
        double invRatio = 1.0 / rateRatio_;  // inputRate / outputRate (e.g., 48000/44100 = 1.0884)
        length_t inFramesNeeded = (length_t)std::ceil(nFrames * invRatio);
        // Phase 1 perf: Use pre-allocated buffers instead of malloc per block.
        // One flat allocation of nChannels * stride, so a width change costs one
        // resize rather than N (and, in the steady state, none).
        ensureResampleBuffers(nChannels, (std::size_t) inFramesNeeded);
        const std::size_t stride = resampleStride_;

        // Phase 3 Optimization: Batch input pulling for resampling path (same as passthrough)
        // Instead of per-sample pullStereoFrameFrozen calls, use batching with cached state
        length_t inProduced = 0;
        length_t inOffset = 0;

        while (inProduced < inFramesNeeded) {
            // PROPOSAL 60 M10: A LEAD-IN OF SILENCE before root position 0
            // (the backing delayed past the timeline's start). Served first,
            // at the ENGINE rate like every other frame, and counted as
            // produced: the transport moves through it.
            if (const length_t n = takeLeadIn_(inFramesNeeded - inProduced)) {
                for (std::size_t c = 0; c < nChannels; ++c) {
                    float *dst = resampleBuf_.data() + c * stride + inOffset;
                    std::fill(dst, dst + n, 0.0f);
                    if (fadeDone_ < fadeLen_) blendFlipFade_(dst, c, (std::size_t) n);
                }
                if (fadeDone_ < fadeLen_)
                    fadeDone_ = (uint32_t) std::min<uint64_t>(fadeLen_, (uint64_t) fadeDone_ + n);
                servedEpoch_.store(root->contentEpochNow(), std::memory_order_relaxed);
                inOffset += n;
                inProduced += n;
                continue;
            }

            // Step 1: Cache atomic state ONCE per batch
            uint64_t pos = currentPos_.load(std::memory_order_relaxed);
            const bool loopValid = cycleEnabled_.load(std::memory_order_relaxed);
            const uint64_t loopStart = loopStart_.load(std::memory_order_relaxed);
            const uint64_t loopEnd = loopEnd_.load(std::memory_order_relaxed);

            // Handle loop wrapping
            if (loopValid && pos >= loopEnd) {
                if (loopEnd > loopStart || loopStartLeadIn_.load(std::memory_order_relaxed) > 0) {
                    pos = loopStart;
                    // M10: a cycle start below root position 0 re-arms the
                    // lead-in, served at the top of the next batch.
                    const uint64_t sli = loopStartLeadIn_.load(std::memory_order_relaxed);
                    leadIn_.store(sli, std::memory_order_relaxed);
                    prevFrozenPage_ = nullptr;
                    cancelFlipFade_();   // M8: the old stream does not wrap
                    // fix/loop-behaviour, issue h (point 5): publish the
                    // wrapped position IMMEDIATELY, not only after a
                    // successful batch below. The readahead thread polls
                    // currentPos_ to know the playhead; if the very first
                    // post-wrap page is a miss, the batch loop breaks below
                    // WITHOUT ever storing pos, and currentPos_ is left at
                    // its pre-wrap value (>= loopEnd) — so the readahead
                    // never learns the wrap happened and keeps demanding
                    // pages past loopEnd_ that can never play.
                    currentPos_.store(pos, std::memory_order_relaxed);
                    if (sli > 0) continue;
                }
            }

            // Step 2: Validate/load page (always: updateFrozenPage also detects
            // pages outdated by an edit mid-playback, and early-returns cheaply
            // when the held page is still current)
            updateFrozenPage(pos, root);

            // If page not available, stop pulling
            if (!currentFrozenPage_ || currentFrozenPage_->validAspects == 0) {
                lastPullExit_.store((std::uint8_t) PullExit::NoPage, std::memory_order_relaxed);
                readaheadCv_.notify_one();
                break;
            }

            // Step 3: Compute safe batch size for input pulling
            length_t batchSize = inFramesNeeded - inProduced;

            // Limit to the page's fixed timeline range. A page may hold fewer
            // rendered frames than its range covers (content ends mid-page);
            // the tail counts as silence, not as a wall, so playback can cross.
            uint64_t framesInPage = twOutputPage::FRAME_CAPACITY - pageFrameOffset_;
            batchSize = std::min(batchSize, (length_t)framesInPage);

            // Limit to loop boundary
            if (loopValid && pos + batchSize > loopEnd) {
                batchSize = (length_t)(loopEnd - pos);
            }

            // NO FRONTIER TEST (QBX-483, playback inv. 30): see the
            // passthrough path below.

            // Step 4: Fast path - copy batch from frozen page into resampling buffers
            if (batchSize > 0) {
                // Only [0, validFrames) holds rendered samples; the rest of the
                // page's range is silence (buffer tail may be stale pool data).
                length_t dataFrames = (pageFrameOffset_ < cachedPageValidFrames_)
                    ? std::min(batchSize, (length_t)(cachedPageValidFrames_ - pageFrameOffset_))
                    : 0;
                // §4.4: the width we may act on is the width of the page IN HAND,
                // never the producer's declared width — this path is exactly the
                // one on which proposal 16 hands the RT callback a stale page.
                for (std::size_t c = 0; c < nChannels; ++c) {
                    const idx_t src = twPageClampChannel(*currentFrozenPage_, (idx_t) c);
                    const float *pageData = currentFrozenPage_->channelPtr(src) + pageFrameOffset_;
                    float *dst = resampleBuf_.data() + c * stride + inOffset;
                    std::copy(pageData, pageData + dataFrames, dst);
                    if (dataFrames < batchSize) {
                        std::fill(dst + dataFrames, dst + batchSize, 0.0f);
                    }
                    // M8: the flip crossfade, at the ENGINE rate (before the
                    // resampler), so both paths blend the same frames.
                    if (fadeDone_ < fadeLen_) blendFlipFade_(dst, c, (std::size_t) batchSize);
                }
                if (fadeDone_ < fadeLen_)
                    fadeDone_ = (uint32_t) std::min<uint64_t>(fadeLen_, (uint64_t) fadeDone_ + batchSize);

                // Step 5: Update state ONCE per batch
                pageFrameOffset_ += batchSize;
                pos += batchSize;
                inOffset += batchSize;
                inProduced += batchSize;
                currentPos_.store(pos, std::memory_order_relaxed);
            } else {
                break;
            }
        }

        if (inProduced == 0) {
            // DEBUG: why did the batch loop break without producing anything?
            static int stallLogCounter = 0;
            if (stallLogCounter++ % 200 == 0) {
                uint64_t pos = currentPos_.load(std::memory_order_relaxed);
                TW_LOGD( "playback", "[STALL] pullBlock(resample) produced 0: pos=%llu page=%s pageStart=%llu offs=%zu cachedValid=%u pageValid=%u pageEpoch=%llu epochNow=%llu readahead=%llu cycle=%d loopEnd=%llu",
                        (unsigned long long)pos,
                        currentFrozenPage_ ? "held" : "NULL",
                        currentFrozenPage_ ? (unsigned long long)currentFrozenPage_->startPosition : 0ULL,
                        pageFrameOffset_,
                        cachedPageValidFrames_,
                        currentFrozenPage_ ? currentFrozenPage_->validFrames : 0u,
                        currentFrozenPage_ ? (unsigned long long)currentFrozenPage_->contentEpoch.load() : 0ULL,
                        (unsigned long long)root->contentEpochNow(),
                        (unsigned long long)readaheadComputedUpTo_.load(std::memory_order_acquire),
                        (int)cycleEnabled_.load(std::memory_order_relaxed),
                        (unsigned long long)loopEnd_.load(std::memory_order_relaxed) );
            }
            // Caller's buffers must be large enough to hold nFrames
            zeroChannels(outChannels, nChannels, 0, (std::size_t) nFrames);
            return 0;
        }

        // Linear interpolation resampling: advance through input at invRatio rate
        // For output sample i, read from input at position i * invRatio
        double step = invRatio;  // inputRate / outputRate
        length_t outProduced = 0;
        for (std::size_t c = 0; c < nChannels; ++c) {
            const float *in = resampleBuf_.data() + c * stride;
            float *out = outChannels[c];
            if (!out) continue;
            for (length_t i = 0; i < nFrames; ++i) {
                double p = (double)i * step;
                length_t k = (length_t)p;
                double frac = p - (double)k;

                if (k + 1 < inProduced) {
                    out[i] = in[k] + (in[k+1] - in[k]) * (float)frac;
                } else if (k < inProduced) {
                    out[i] = in[k];
                } else {
                    out[i] = 0.0f;
                }
            }
        }
        outProduced = nFrames;
        if (inProduced >= inFramesNeeded)
            lastPullExit_.store((std::uint8_t) PullExit::Full, std::memory_order_relaxed);

        // currentPos_ was already advanced by exactly the input frames consumed
        // (Step 5 stores per batch). It must NOT be rewritten from outProduced:
        // pageFrameOffset_ advanced by inProduced in lockstep with the position,
        // and rounding the position back from the output-frame count makes the
        // page offset drift ahead of the playhead by up to a frame per block —
        // until the offset exhausts a page while the playhead is still inside
        // it, which pins playback permanently. The sub-frame phase loss per
        // block is inherent to this per-block linear resampler.

        // Diagnostic: check if output is silence
        bool isSilent = true;
        for (std::size_t c = 0; c < nChannels && isSilent; ++c) {
            const float *out = outChannels[c];
            if (!out) continue;
            for (length_t i = 0; i < outProduced && isSilent; ++i) {
                if (out[i] != 0.0f) isSilent = false;
            }
        }
        if (isSilent && outProduced > 0) {
            static int silenceCount = 0;
            uint64_t playPos = currentPos_.load(std::memory_order_relaxed);
            int64_t gap = (int64_t)readaheadComputedUpTo_.load(std::memory_order_acquire) - (int64_t)playPos;
            if (++silenceCount == 1 || silenceCount % 100 == 0) {
                TW_LOGD( "playback", "[SILENCE] Callback #%d producing %lld silent frames at playback=%llu, readahead=%llu, gap=%.2f sec",
                        silenceCount, (long long)outProduced, playPos, readaheadComputedUpTo_.load(std::memory_order_acquire), (double)gap / 48000.0 );
            }
        }

        return outProduced;
    }

    // Phase 2 Optimization: Batching architecture for passthrough (no per-sample atomic loads)
    // Cache atomic state once, compute safe batch size, use tight operations for batch
    length_t produced = 0;
    length_t outOffset = 0;

    while (produced < nFrames) {
        // PROPOSAL 60 M10: the lead-in (see the resample path above).
        if (const length_t n = takeLeadIn_(nFrames - produced)) {
            for (std::size_t c = 0; c < nChannels; ++c) {
                float *out = outChannels[c];
                if (!out) continue;
                std::memset(out + outOffset, 0, (std::size_t) n * sizeof(float));
                if (fadeDone_ < fadeLen_) blendFlipFade_(out + outOffset, c, (std::size_t) n);
            }
            if (fadeDone_ < fadeLen_)
                fadeDone_ = (uint32_t) std::min<uint64_t>(fadeLen_, (uint64_t) fadeDone_ + n);
            servedEpoch_.store(root->contentEpochNow(), std::memory_order_relaxed);
            noteServedSpan_((uint64_t) n, root->contentEpochNow());
            outOffset += n;
            produced += n;
            continue;
        }

        // Step 1: Cache atomic state ONCE per batch
        uint64_t pos = currentPos_.load(std::memory_order_relaxed);
        const bool loopValid = cycleEnabled_.load(std::memory_order_relaxed);
        const uint64_t loopStart = loopStart_.load(std::memory_order_relaxed);
        const uint64_t loopEnd = loopEnd_.load(std::memory_order_relaxed);

        // Handle loop wrapping (before page load)
        if (loopValid && pos >= loopEnd) {
            const uint64_t sli = loopStartLeadIn_.load(std::memory_order_relaxed);
            if (loopEnd > loopStart || sli > 0) {
                pos = loopStart;
                leadIn_.store(sli, std::memory_order_relaxed);   // M10
                prevFrozenPage_ = nullptr;  // Reset state chain for loop restart
                cancelFlipFade_();   // M8: the old stream does not wrap
                // fix/loop-behaviour, issue h (point 5): publish the wrap AT
                // the wrap, not only after a successful batch — see the
                // resample path's identical fix above for why.
                currentPos_.store(pos, std::memory_order_relaxed);
                if (sli > 0) continue;
            }
        }

        // Step 2: Validate/load page (always: updateFrozenPage also detects
        // pages outdated by an edit mid-playback, and early-returns cheaply
        // when the held page is still current)
        updateFrozenPage(pos, root);

        // If page not available, output silence and stop
        if (!currentFrozenPage_ || currentFrozenPage_->validAspects == 0) {
            lastPullExit_.store((std::uint8_t) PullExit::NoPage, std::memory_order_relaxed);
            zeroChannels(outChannels, nChannels, (std::size_t) outOffset,
                         (std::size_t) (nFrames - produced));
            readaheadCv_.notify_one();  // Wake readahead to fetch page
            return produced;
        }

        // Step 3: Compute safe batch size (frames until page end, loop boundary, etc.)
        length_t batchSize = nFrames - produced;

        // Limit to the page's fixed timeline range. A page may hold fewer
        // rendered frames than its range covers (content ends mid-page);
        // the tail counts as silence, not as a wall, so playback can cross.
        uint64_t framesInPage = twOutputPage::FRAME_CAPACITY - pageFrameOffset_;
        batchSize = std::min(batchSize, (length_t)framesInPage);

        // Limit to loop boundary (if looping and approaching loop end)
        if (loopValid && pos + batchSize > loopEnd) {
            batchSize = (length_t)(loopEnd - pos);
        }

        // NO FRONTIER TEST (QBX-483, playback inv. 30). The batch used to be
        // limited to the readahead frontier, and a position at or past it was
        // an underrun (PullExit::Frontier) - with a valid page in hand. The
        // frontier is the readahead's own bookkeeping, a LOWER bound on what
        // is frozen, raised only by its own passes, and it lags whoever else
        // freezes pages: a demand worker installs the page under a seek's
        // playhead and the frontier moves on the readahead's next pass (20 ms,
        // or a whole callback later on a loaded box). The page in hand is its
        // own proof: updateFrozenPage() accepted it (valid aspects - a
        // mid-render placeholder never has them -, its own start, a usable
        // width; current, or proposal 16's stale fallback, which is there to
        // be played rather than silence), and its range already bounds the
        // batch. Refusing it was a short pull and, outside a Closure, a
        // stalled clock; the live lane's in-order read then lost a block.

        // Step 4: Fast path - copy batch from frozen page
        if (batchSize > 0) {
            // Only [0, validFrames) holds rendered samples; the rest of the
            // page's range is silence (buffer tail may be stale pool data).
            length_t dataFrames = (pageFrameOffset_ < cachedPageValidFrames_)
                ? std::min(batchSize, (length_t)(cachedPageValidFrames_ - pageFrameOffset_))
                : 0;
            for (std::size_t c = 0; c < nChannels; ++c) {
                float *out = outChannels[c];
                if (!out) continue;
                const idx_t src = twPageClampChannel(*currentFrozenPage_, (idx_t) c);
                const float *pageData = currentFrozenPage_->channelPtr(src) + pageFrameOffset_;
                std::copy(pageData, pageData + dataFrames, out + outOffset);
                if (dataFrames < batchSize) {
                    std::memset(out + outOffset + dataFrames, 0,
                                (batchSize - dataFrames) * sizeof(float));
                }
                // M8: the flip crossfade (see setReadAhead()).
                if (fadeDone_ < fadeLen_) blendFlipFade_(out + outOffset, c, (std::size_t) batchSize);
            }
            if (fadeDone_ < fadeLen_)
                fadeDone_ = (uint32_t) std::min<uint64_t>(fadeLen_, (uint64_t) fadeDone_ + batchSize);

            // QBX-481: this batch's page and epoch, for the live lane's gate
            // (servedSpans(): a pull that crosses into a page of another
            // epoch is two verdicts, not one).
            noteServedSpan_((uint64_t) batchSize, currentFrozenPage_->contentEpoch.load());

            // Step 5: Update state ONCE per batch (not per-sample)
            pageFrameOffset_ += batchSize;
            pos += batchSize;
            outOffset += batchSize;
            produced += batchSize;

            // Store position once per batch
            currentPos_.store(pos, std::memory_order_relaxed);
        } else {
            // Safety: batchSize is 0, output remainder and exit
            zeroChannels(outChannels, nChannels, (std::size_t) outOffset,
                         (std::size_t) (nFrames - produced));
            return produced;
        }
    }

    lastPullExit_.store((std::uint8_t) PullExit::Full, std::memory_order_relaxed);
    return produced;
}

void AudioEngine::advanceWithoutAudio(length_t nFrames) {
    if (nFrames <= 0) return;
    // M10: a lead-in owed is consumed first, as the pull would serve it.
    while (nFrames > 0) {
        const length_t n = takeLeadIn_(nFrames);
        if (n == 0) break;
        nFrames -= n;
    }
    if (nFrames <= 0) return;
    uint64_t pos = currentPos_.load(std::memory_order_relaxed);
    const bool loopValid = cycleEnabled_.load(std::memory_order_relaxed);
    const uint64_t loopStart = loopStart_.load(std::memory_order_relaxed);
    const uint64_t loopEnd = loopEnd_.load(std::memory_order_relaxed);
    uint64_t left = (uint64_t) nFrames;
    // The same wrap rule as the pull's batch loop: a position AT or past the
    // cycle end goes to the cycle start, and a step never crosses the end.
    // Bounded by construction: every pass either wraps once or consumes all of
    // what is left, and a pass that wraps then consumes.
    for (int guard = 0; left > 0 && guard < 64; ++guard) {
        if (loopValid && loopEnd > loopStart && pos >= loopEnd) {
            pos = loopStart;
            prevFrozenPage_ = nullptr;
        }
        uint64_t step = left;
        if (loopValid && loopEnd > loopStart && pos < loopEnd && pos + step > loopEnd)
            step = loopEnd - pos;
        pos  += step;
        left -= step;
    }
    currentPos_.store(pos, std::memory_order_relaxed);
    // The page in hand no longer covers the playhead's offset as the batch
    // loop left it; the next pull re-derives the cursor (or drops the page)
    // in updateFrozenPage(). Wake the readahead: it is behind, or we would
    // not be here.
    readaheadCv_.notify_one();
}

void AudioEngine::updateFrozenPage(uint64_t desiredPos, twComponent *root) {
    // Calculate which page this position belongs to
    uint64_t pageSize = twOutputPage::FRAME_CAPACITY;
    offset_t pageStartPos = twFloorAlign( desiredPos, (offset_t) pageSize );

    // DEBUG: Track readahead gap
    static int gapLogCounter = 0;

    // Current content epoch: pages rendered before the last edit are stale
    // even though their validAspects are still set (lock-free atomic read).
    const uint64_t epochNow = root->contentEpochNow();

    // A generation change means the page object was invalidated/repurposed
    // (invalidateAllPages) — its buffer cannot be trusted at all; drop hard.
    if (currentFrozenPage_ &&
        currentFrozenPage_->generation != currentPageGeneration_) {
        currentFrozenPage_ = nullptr;
        prevFrozenPage_ = nullptr;
    }

    // WIDTH MISMATCH IS A MISS (proposal 36 §4.5). Every acceptance below —
    // the fast path, the stale-held fallback, the stalePredecessor fallback —
    // is gated on this, because the stale fallbacks are the ONE path on which a
    // page frozen before a project width change can reach the RT callback. A
    // page of the wrong width is not degraded audio, it is a different
    // geometry; serving it would be reading the wrong bytes on the audio
    // thread. Dropping the held page here also covers the heldStillCovers fast
    // path below without a second test.
    const idx_t widthNow = root->getOutputChannels();
    if (currentFrozenPage_ && !twPageWidthUsable(currentFrozenPage_.get(), widthNow)) {
        currentFrozenPage_ = nullptr;
        prevFrozenPage_ = nullptr;
    }

    // A held page from an older content epoch is still a consistent waveform
    // (proposal 16): it stays playable as a FALLBACK, but no longer satisfies
    // the fast path — every batch re-checks the cache for its re-frozen
    // replacement so the edit becomes audible as soon as it lands.
    const bool heldIsStale = currentFrozenPage_ &&
        currentFrozenPage_->contentEpoch.load() < epochNow;

    // If we're still in the current valid page, there is no page to CHOOSE —
    // but the cursor still has to be re-derived below, because desiredPos can
    // move inside the held page without the batch loop having walked it there
    // (a cycle wrap back into this same page is exactly that case). Falling
    // through to the tail costs two integer ops; the cache lookup stays behind
    // this branch so the steady state never touches the page map.
    const bool heldStillCovers = currentFrozenPage_ && !heldIsStale &&
        currentFrozenPage_->startPosition == pageStartPos &&
        currentFrozenPage_->validAspects != 0;

    if (!heldStillCovers) {
        // Lock-free cache lookup (read-only audio thread).
        // Audio thread never allocates pages, only reads existing ones.
        // Read-ahead thread allocates and freezes pages; this just reads the cache.
        // QBX-325: a page a re-root HANDED over is taken from there, without
        // the cache's try-lock (property 8); every other page is looked up.
        std::shared_ptr<twOutputPage> page;
        const bool handed = [&] {
            const std::shared_ptr<twOutputPage> *h =
                rerootHandoffFor(root, pageStartPos, epochNow, widthNow);
            if (!h) return false;
            page = *h;   // refcount increment: lock-free, no allocation
            rerootHandoffsAdopted_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }();
        bool lockBusy = false;
        if (!handed) page = root->getPageIfExists(pageStartPos, lockBusy);
        // QBX-464 (playback inv. 23): A BUSY LOCK AT A CROSSING IS NOT A MISS.
        // The lookup above is a try-lock, and a demand worker installing a
        // page or the readahead walking the cache holds that lock often while
        // a re-freeze runs. Inside a page that costs nothing (the held page
        // covers the position); at the crossing into the next page nothing is
        // held, and the pull came up short - silence for the rest of the
        // block and a stalled clock, which shifts the live lane after it
        // (QBX-464: a 768-frame stall in live_folder_instrument_lag's
        // constrain-on onset). So the pull looks the next page up ahead of
        // the crossing (the steady-state branch below), and a crossing whose
        // own lookup is busy takes THAT page instead of nothing. It goes
        // through the same ladder a lookup result does - the fast path, the
        // stale fallback, the holds - so it is served exactly as if the
        // lookup had returned it. Only when busy: a lookup that ran is the
        // authority on what the cache holds now.
        bool fromLookAhead = false;
        if (!handed && !page && lockBusy && nextFrozenPage_ &&
            nextFrozenRoot_ == root &&
            nextFrozenPage_->startPosition == pageStartPos &&
            nextFrozenPage_->generation.load() == nextFrozenGen_) {
            page = nextFrozenPage_;
            fromLookAhead = true;
        }
        // Proposal 60 M8: while a running flip is pending, a page of the NEW
        // alignment is never adopted at the OLD offset; the old offset is
        // served from old pages until maybeFlipReadAhead_() moves.
        // QBX-438: so is a page the live lane's flip has not reached yet
        // (setLiveHoldEpoch) - SOFTLY, see the miss branch below.
        auto flipHeld = [this](const std::shared_ptr<twOutputPage> &p) {
            return flipHoldEpoch_ != 0 && p && p->contentEpoch.load() >= flipHoldEpoch_;
        };
        auto heldBack = [this, &flipHeld](const std::shared_ptr<twOutputPage> &p) {
            return flipHeld(p) ||
                   ( liveHoldEpoch_ != 0 && p && p->contentEpoch.load() >= liveHoldEpoch_ );
        };
        // The fresh page, judged WITHOUT the live hold: what the miss branch
        // adopts when nothing older covers the position.
        auto freshUsable = [&](const std::shared_ptr<twOutputPage> &p) {
            return p && p->validAspects != 0 && p->contentEpoch.load() >= epochNow &&
                   !flipHeld(p) && twPageWidthUsable(p.get(), widthNow) &&
                   p->startPosition == pageStartPos;
        };
        if (page && page->validAspects != 0 &&
            page->contentEpoch.load() >= epochNow &&
            !heldBack(page) &&
            twPageWidthUsable(page.get(), widthNow) &&
            // Trust the page's OWN startPosition, never the map key it was
            // found under (cf. twPluginInsert's upstream page read).
            page->startPosition == pageStartPos) {
            // Page is ready; switch to it
            // QBX-439: THE LIVE HAND-BACK SEAM (setLiveSeam). The page in hand
            // at this very root position is OLDER than the disarm's epoch T and
            // this one is at least T: it is the re-summed page bringing the
            // departing track back while the ring fades its copy out - so it
            // fades in from the page in hand instead of coming in hard on top
            // of the ring's fade. Once a page at least T is in hand nothing
            // older is ever "in hand here" again, so a seam fades once; an
            // edit's re-freeze later (T still set) is adopted hard as always.
            // (A frozen page carries no stalePredecessor - freezing clears
            // it - so the page in hand is the only old stream there is.)
            // QBX-444: THE ARM SEAM, the mirror (setLiveSeam's armEpoch A).
            // The page in hand is older than A and still HAS the arriving
            // track; this one lacks it while the ring brings it in - so it
            // fades in from the page in hand by the same rule, and the caller
            // fades the ring in over the same frames (liveArmSeamStarted()).
            auto crosses = [&](uint64_t seam) {
                return seam != 0 && page->contentEpoch.load() >= seam &&
                       currentFrozenPage_->contentEpoch.load() < seam;
            };
            if (liveSeamFade_ > 0 && fadeDone_ >= fadeLen_ &&
                currentFrozenPage_ && currentFrozenPage_->validAspects != 0 &&
                currentFrozenPage_->startPosition == pageStartPos &&
                twPageWidthUsable(currentFrozenPage_.get(), widthNow)) {
                const bool disarmSeam = crosses(liveSeamEpoch_);
                const bool armSeam    = crosses(liveArmSeamEpoch_);
                // QBX-485: the retake seam - only from a page in hand that
                // HOLDS the departing members (of the retake window).
                const std::uint64_t inHand = currentFrozenPage_->contentEpoch.load();
                const bool retakeSeam = liveRetakeTo_ != 0 &&
                                        page->contentEpoch.load() >= liveRetakeTo_ &&
                                        inHand >= liveRetakeFrom_ && inHand < liveRetakeTo_;
                if (disarmSeam || armSeam || retakeSeam) {
                    fadeOldPage_   = currentFrozenPage_;
                    fadeOldOffset_ = (std::size_t)(desiredPos - (uint64_t)pageStartPos);
                    fadeLen_  = (uint32_t)std::min<uint64_t>(
                        liveSeamFade_, (uint64_t)pageSize - fadeOldOffset_);
                    fadeDone_ = 0;
                }
                if (disarmSeam) liveSeamFades_.fetch_add(1, std::memory_order_relaxed);
                if (armSeam) {
                    liveArmSeamStarted_ = true;
                    liveArmSeamFades_.fetch_add(1, std::memory_order_relaxed);
                }
                if (retakeSeam && !armSeam) {
                    liveArmSeamStarted_ = true;
                    liveRetakeSeamFades_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            prevFrozenPage_ = currentFrozenPage_;
            currentFrozenPage_ = page;
            notePageLookup(handed ? PageLookup::Handed : PageLookup::Found);

            // DEBUG: Page found
            if (gapLogCounter++ % 500 == 0) {
                int64_t gap = (int64_t)readaheadComputedUpTo_.load(std::memory_order_acquire) - (int64_t)pageStartPos;
                TW_LOGD( "playback", "[AUDIO] Page FOUND: playback=%llu, readahead computed=%llu, gap=%lld frames (%.2f sec at 48k)",
                        pageStartPos, readaheadComputedUpTo_.load(std::memory_order_acquire), gap, (double)gap / 48000.0 );
            }
        } else if (currentFrozenPage_ &&
                   currentFrozenPage_->startPosition == pageStartPos &&
                   currentFrozenPage_->validAspects != 0) {
            // No current-epoch page yet, but the (stale) held page still covers
            // this position: keep playing pre-edit audio rather than going silent
            // while the readahead re-freezes the page (proposal 16).
            notePageLookup(PageLookup::StaleHeld);
            readaheadCv_.notify_one();
            if (gapLogCounter++ % 500 == 0) {
                TW_LOGW( "playback", "[AUDIO] Serving STALE page at %llu as fallback (epoch %llu < %llu), awaiting re-freeze",
                        (unsigned long long)pageStartPos,
                        (unsigned long long)currentFrozenPage_->contentEpoch.load(),
                        (unsigned long long)epochNow );
            }
        } else if (auto fallbackPage = [&]() -> std::shared_ptr<twOutputPage> {
                       // Stale-but-frozen fallback from the cache: either the
                       // pre-edit page still sitting in the map, or — if the map
                       // entry is already a mid-render placeholder — the pre-edit
                       // page it replaced (kept reachable as stalePredecessor).
                       if (page && page->validAspects != 0 && !heldBack(page)) return page;
                       if (page) {
                           std::shared_ptr<twOutputPage> pred =
                               std::atomic_load(&page->stalePredecessor);
                           if (!heldBack(pred)) return pred;
                       }
                       return nullptr;
                   }();
                   fallbackPage && fallbackPage->validAspects != 0 &&
                   twPageWidthUsable(fallbackPage.get(), widthNow) &&
                   fallbackPage->startPosition == pageStartPos) {
            // Crossed into a page whose re-freeze is pending or in flight; adopt
            // the pre-edit page as fallback (proposal 16). The fast path stays
            // unsatisfied (stale epoch), so adoption of the fresh page is retried
            // every batch.
            prevFrozenPage_ = currentFrozenPage_;
            currentFrozenPage_ = fallbackPage;
            notePageLookup(PageLookup::StaleFallback);
            readaheadCv_.notify_one();
            if (gapLogCounter++ % 500 == 0) {
                TW_LOGW( "playback", "[AUDIO] Adopted STALE fallback page at %llu, awaiting re-freeze",
                        (unsigned long long)pageStartPos );
            }
        } else if (liveHoldEpoch_ != 0 && freshUsable(page)) {
            // QBX-438: the live hold refused the fresh page, and no older one
            // covers the position: a hold is never worth a silent backing.
            // The ring's gate still guards the entries (the disarm cut).
            prevFrozenPage_ = currentFrozenPage_;
            currentFrozenPage_ = page;
            liveHoldMisses_.fetch_add(1, std::memory_order_relaxed);
            notePageLookup(handed ? PageLookup::Handed : PageLookup::Found);
        } else {
            // Page not ready; check if within underrun threshold or too far behind
            int64_t gap = (int64_t)readaheadComputedUpTo_.load(std::memory_order_acquire) - (int64_t)pageStartPos;

            // Phase 6b: Underrun detection
            if (gap >= 0 && gap < (int64_t)underrunThresholdFrames_) {
                // Gap is small (< 1 sec): output silence but continue (graceful degradation)
                if (gapLogCounter++ % 50 == 0) {
                    TW_LOGW( "playback", "[AUDIO] UNDERRUN THRESHOLD: gap=%.2f sec (< 1 sec), outputting silence for recovery",
                            (double)gap / 48000.0 );
                }
            } else {
                // Gap is large or negative: serious issue
                if (gapLogCounter++ % 10 == 0 || gap < 0) {
                    TW_LOGW( "playback", "[AUDIO] Page MISSING: playback wants=%llu, readahead computed=%llu, gap=%lld frames (%.2f sec at 48k) ***SILENCE*** (%s; page epoch %lld, now %llu, held %d)",
                            pageStartPos, readaheadComputedUpTo_.load(std::memory_order_acquire), gap, (double)gap / 48000.0,
                            lockBusy ? "MISS-lock-busy" : page ? "MISS-not-current" : "MISS-absent",
                            page ? (long long)page->contentEpoch.load() : -1LL,
                            (unsigned long long)epochNow, page ? (int)heldBack(page) : -1 );
                }
            }

            notePageLookup(lockBusy ? PageLookup::MissBusy
                           : page   ? PageLookup::MissNotCurrent
                                    : PageLookup::MissAbsent);
            currentFrozenPage_ = nullptr;
            pageFrameOffset_ = 0;
            readaheadCv_.notify_one();
        }
        if (fromLookAhead && currentFrozenPage_ && currentFrozenPage_.get() == page.get())
            busyCrossingsServed_.fetch_add(1, std::memory_order_relaxed);
    } else {
        notePageLookup(PageLookup::Held);
        // QBX-464: THE LOOK-AHEAD. In the last quarter of the held page, look
        // the next one up (the same try-lock) until a valid page is in hand,
        // and again whenever it has gone stale or been repurposed. A busy
        // attempt keeps what was there; a stale page is kept until a valid
        // newer one is seen (it is still the stale fallback proposal 16 would
        // serve). No allocation: a shared_ptr copy, as every lookup is.
        const offset_t nextStart = pageStartPos + (offset_t) pageSize;
        if ((offset_t) desiredPos + (offset_t) (pageSize / 4) >= nextStart) {
            const bool have = nextFrozenPage_ && nextFrozenRoot_ == root &&
                nextFrozenPage_->startPosition == nextStart &&
                nextFrozenPage_->generation.load() == nextFrozenGen_ &&
                nextFrozenPage_->validAspects != 0 &&
                nextFrozenPage_->contentEpoch.load() >= epochNow;
            if (!have) {
                bool busy = false;
                std::shared_ptr<twOutputPage> p = root->getPageIfExists(nextStart, busy);
                if (p && p->validAspects != 0 && p->startPosition == nextStart) {
                    nextFrozenGen_  = p->generation.load();
                    nextFrozenPage_ = std::move(p);
                    nextFrozenRoot_ = root;
                }
            }
        }
    }

    // ONE tail, reached by every branch: the cursor is DERIVED from the page we
    // ended up holding and the position we were asked for. It is never carried
    // over from a previous call — the batch loops advance it in lockstep with
    // the playhead, but a cycle wrap (pullBlock) rewrites the playhead without
    // touching the offset, so anything that trusted the carried value read the
    // page at the PRE-WRAP offset while the playhead reported loopStart.
    // Deriving it here is what makes "what you hear" == "where the playhead is"
    // on every path, including the two that used to return early.
    // Proposal 21 L1a: publish what we are SERVING, on every exit including
    // the miss paths, so the live lane's epoch gate reads the page in hand
    // rather than looking it up a second time (and possibly getting another).
    servedEpoch_.store( currentFrozenPage_ ? currentFrozenPage_->contentEpoch.load()
                                           : 0,
                        std::memory_order_relaxed );
    if (currentFrozenPage_) {
        currentPageStartPos_ = (uint64_t)currentFrozenPage_->startPosition;
        pageFrameOffset_ = (size_t)(desiredPos - currentPageStartPos_);
        // Phase 2 perf: Cache validFrames to avoid repeated loads in batching loop.
        // pageFrameOffset_ may exceed validFrames: that region of the page's
        // range is silence, and the pull paths handle it without reading samples.
        cachedPageValidFrames_ = currentFrozenPage_->validFrames;
        currentPageGeneration_ = currentFrozenPage_->generation.load();
    }
}

void AudioEngine::seekTo(uint64_t offsetSamples) {
    // The graph is deliberately NOT touched here. A seek moves the ENGINE's
    // read position; it does not move the graph's cursors.
    //
    // This used to do synthOutput_->seekTo(offsetSamples) + ->reset(). Both
    // take only the component's mutex(), while a page freeze serializes on its
    // cursorMutex_ — so a seek arriving between an in-flight freeze's
    // seekTo(page->startPosition) and its renderFrames() rewrote the cursor
    // that render was about to use, and the whole 65536-frame page came out as
    // the audio of the SEEK TARGET while being cached under, and served for,
    // the original startPos. That is the wrong-position playback symptom.
    //
    // Nothing is lost: the first page after a seek is a chain discontinuity
    // (readaheadPrevPage_ is cleared just below), and freezePage_nolock answers
    // a discontinuity with reset() + seekTo(startPos) ITSELF — scoped to the
    // one freeze that needs it, under that component's cursorMutex_.
    // Proposal 60 M6: a TIMELINE target, read at target + path(root).
    adoptReadAhead_();
    cancelFlipFade_();
    setRootReadPos_((int64_t) offsetSamples + readAhead_.load(std::memory_order_relaxed));
    currentFrozenPage_ = nullptr;  // Clear frozen page cache
    prevFrozenPage_ = nullptr;
    nextFrozenPage_ = nullptr;     // QBX-464
    pageFrameOffset_ = 0;

    // Reset read-ahead state chain on seek (may skip pages)
    readaheadPrevPage_ = nullptr;
    readaheadComputedUpTo_.store(0, std::memory_order_release);

    // Reconfigure resamplers for new position
    resetResamplers();
}

void AudioEngine::requestSeek(uint64_t offsetSamples, uint64_t ticket) {
    // Post the target; the RT pull thread adopts it at the top of pullBlock().
    // Ordered so the RT's acquire-exchange of seekPending_ sees seekTarget_.
    // QBX-538: the target and its ticket as a pair, under a sequence word
    // (one writer at a time: the main thread, and a re-root's seek).
    seekSeq_.fetch_add(1, std::memory_order_acq_rel);   // odd: writing
    seekTarget_.store(offsetSamples, std::memory_order_release);
    seekTicket_.store(ticket, std::memory_order_release);
    seekSeq_.fetch_add(1, std::memory_order_acq_rel);   // even: stable
    seekPending_.store(true, std::memory_order_release);
}

std::size_t AudioEngine::readRerootFadeSource(float *const *dst, std::size_t nChannels,
                                              std::size_t frames, std::uint64_t pos) const {
    if (!dst) return 0;
    zeroChannels(dst, nChannels, 0, frames);
    if (!passthrough_ || !rerootOldPage_) return 0;
    const offset_t cap = (offset_t) twOutputPage::FRAME_CAPACITY;
    const int64_t  rr  = (int64_t) pos + rerootOldReadAhead_;
    std::size_t done = 0;
    while (done < frames) {
        const int64_t at = rr + (int64_t) done;
        const twOutputPage *pg = nullptr;
        const twOutputPage *cand[2] = { rerootOldPage_.get(), rerootOldNext_.get() };
        const uint64_t      gens[2] = { rerootOldGen_, rerootOldNextGen_ };
        for (int k = 0; k < 2; ++k) {
            const twOutputPage *p = cand[k];
            if (p && p->validAspects != 0 && p->generation.load() == gens[k] &&
                at >= (int64_t) p->startPosition &&
                at < (int64_t) p->startPosition + (int64_t) cap) { pg = p; break; }
        }
        if (!pg) break;
        const std::size_t off = (std::size_t) (at - (int64_t) pg->startPosition);
        const std::size_t n   = std::min<std::size_t>(frames - done, (std::size_t) cap - off);
        const std::size_t vf  = (std::size_t) pg->validFrames;
        const std::size_t dn  = off < vf ? std::min<std::size_t>(n, vf - off) : 0;
        for (std::size_t c = 0; c < nChannels; ++c) {
            if (!dst[c]) continue;
            const idx_t src = twPageClampChannel(*pg, (idx_t) c);
            const float *d = pg->channelPtr(src) + off;
            std::copy(d, d + dn, dst[c] + done);
        }
        done += n;
    }
    return done;
}

uint64_t AudioEngine::currentPosition() const {
    // TIMELINE: the root-read position minus the read-ahead in force (M6).
    // Both are written together by the one thread that applies a seek. M10:
    // signed, and the root-read position is currentPos_ less any lead-in.
    const int64_t rr = (int64_t) currentPos_.load(std::memory_order_relaxed)
                     - (int64_t) leadIn_.load(std::memory_order_relaxed);
    const int64_t tl = rr - readAhead_.load(std::memory_order_relaxed);
    return tl > 0 ? (uint64_t) tl : 0;
}

void AudioEngine::setRootReadPos_(int64_t rr) {
    // The lead-in first: a reader of currentPosition() between the two stores
    // sees at worst a position one lead-in early, never a huge one.
    if (rr < 0) {
        leadIn_.store((uint64_t) -rr, std::memory_order_relaxed);
        currentPos_.store(0, std::memory_order_relaxed);
    } else {
        leadIn_.store(0, std::memory_order_relaxed);
        currentPos_.store((uint64_t) rr, std::memory_order_relaxed);
    }
}

void AudioEngine::applyLoopBounds_(int64_t ra) {
    const int64_t s = (int64_t) loopStartTl_.load(std::memory_order_relaxed) + ra;
    const int64_t e = (int64_t) loopEndTl_.load(std::memory_order_relaxed) + ra;
    loopStart_.store(s > 0 ? (uint64_t) s : 0, std::memory_order_relaxed);
    loopStartLeadIn_.store(s < 0 ? (uint64_t) -s : 0, std::memory_order_relaxed);
    loopEnd_.store(e > 0 ? (uint64_t) e : 0, std::memory_order_relaxed);
    loopEndLeadIn_.store(e < 0 ? (uint64_t) -e : 0, std::memory_order_relaxed);
}

length_t AudioEngine::takeLeadIn_(length_t want) {
    uint64_t li = leadIn_.load(std::memory_order_relaxed);
    if (li == 0 || want <= 0) return 0;
    // A cycle whose END lies inside the lead-in wraps there (only a cycle
    // shorter than the backing delay, at the timeline's start, can).
    if (cycleEnabled_.load(std::memory_order_relaxed)) {
        const uint64_t endLi = loopEndLeadIn_.load(std::memory_order_relaxed);
        if (endLi > 0 && li <= endLi) {
            li = loopStartLeadIn_.load(std::memory_order_relaxed);
            currentPos_.store(loopStart_.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
            prevFrozenPage_ = nullptr;
            cancelFlipFade_();
            leadIn_.store(li, std::memory_order_relaxed);
            if (li <= endLi) return 0;   // an empty cycle: nothing to serve
        }
        const uint64_t avail = endLi > 0 ? li - endLi : li;
        const length_t n = (length_t) std::min<uint64_t>(avail, (uint64_t) want);
        leadIn_.store(li - (uint64_t) n, std::memory_order_relaxed);
        return n;
    }
    const length_t n = (length_t) std::min<uint64_t>(li, (uint64_t) want);
    leadIn_.store(li - (uint64_t) n, std::memory_order_relaxed);
    return n;
}

void AudioEngine::setLoopBoundaries(bool enabled, uint64_t start, uint64_t end) {
    // Kept in TIMELINE and served root-read (proposal 60 M6), so a loop wraps
    // at the same timeline frames whatever the read-ahead.
    loopStartTl_.store(start, std::memory_order_relaxed);
    loopEndTl_.store(end, std::memory_order_relaxed);
    applyLoopBounds_(readAhead_.load(std::memory_order_relaxed));
    cycleEnabled_.store(enabled, std::memory_order_relaxed);
}

void AudioEngine::setReadAhead(int64_t frames, uint64_t flipEpoch) {
    // The epoch FIRST: an RT that acquires the new target sees its epoch.
    pendingFlipEpoch_.store(flipEpoch, std::memory_order_relaxed);
    pendingReadAhead_.store(frames, std::memory_order_release);
}

void AudioEngine::adoptReadAhead_() {
    const int64_t ra = pendingReadAhead_.load(std::memory_order_acquire);
    if (readAhead_.exchange(ra, std::memory_order_acq_rel) == ra) return;
    applyLoopBounds_(ra);
}

// --- PROPOSAL 60 M8 (QBX-413, D12): THE RUNNING FLIP ----------------------
//
// A latency publication while the transport runs leaves a new target in
// pendingReadAhead_ with the root epoch its alignment belongs to. Pages older
// than that epoch are aligned for the read-ahead in force; pages at or past it
// for the new one. So the RT keeps reading the OLD offset from OLD pages (the
// hold below keeps updateFrozenPage() from adopting a new-alignment page
// there) until a NEW-alignment page covers the new root-read position, and
// then moves in one step:
//
//   * the timeline position is unchanged: currentPos_ moves by exactly the
//     difference, readAhead_ with it (adoptReadAhead_() re-derives the loop
//     bounds), so currentPosition() does not jump and nothing is a seek;
//   * the old stream's next N frames are still in the page the RT holds, and
//     the first N frames of the new stream are blended from them (the live
//     lane's flip ramp, gain i/N on the new stream);
//   * nothing is dropped, so a flip is never a stall. It waits until the
//     readahead frontier is past the new position, so the first batch after it
//     cannot underrun on the frontier test.
//
// A seek (start, locate, re-root) adopts the target itself and cancels both
// the hold and any fade; so does a cycle wrap for the fade.
void AudioEngine::maybeFlipReadAhead_(twComponent *root, uint64_t want) {
    const int64_t ra  = readAhead_.load(std::memory_order_relaxed);
    const int64_t pra = pendingReadAhead_.load(std::memory_order_acquire);
    if (pra == ra) { flipHoldEpoch_ = 0; return; }
    const uint64_t fe = pendingFlipEpoch_.load(std::memory_order_relaxed);
    if (fe == kAdoptAtSeek || !root) { flipHoldEpoch_ = 0; return; }   // M6: a seek adopts it
    flipHoldEpoch_ = fe;
    // QBX-438: the new alignment's pages are the live flip's too, and the
    // ring still plays entries queued for the old ones: not yet.
    if (liveHoldEpoch_ != 0 && fe >= liveHoldEpoch_) return;

    // Proposal 60 M10: SIGNED. The root-read position is currentPos_ less any
    // lead-in owed, and the new one may lie below 0 (the backing delayed past
    // the timeline's start): that part of the new stream is silence and needs
    // no page.
    const uint64_t li  = leadIn_.load(std::memory_order_relaxed);
    const uint64_t pos = currentPos_.load(std::memory_order_relaxed);
    const int64_t rr  = (int64_t) pos - (int64_t) li;
    const int64_t tl  = rr - ra;
    const int64_t np  = tl + pra;
    const offset_t cap = (offset_t) twOutputPage::FRAME_CAPACITY;
    const idx_t width  = root->getOutputChannels();
    const int64_t last = np + (int64_t) (want > 0 ? want - 1 : 0);
    if (last >= 0) {
        const int64_t first = np > 0 ? np : 0;
        const uint64_t frontier = readaheadComputedUpTo_.load(std::memory_order_acquire);
        if ((int64_t) frontier <= first) return;

        // EVERY page this pull will read at the new position must be of the
        // new alignment already: a flip near a page's end would otherwise
        // cross into an old page and play it at the new offset.
        if (last >= (int64_t) frontier) return;
        for (offset_t ps = twFloorAlign((offset_t) first, cap); ps <= (offset_t) last; ps += cap) {
            bool busy = false;
            std::shared_ptr<twOutputPage> pg = root->getPageIfExists(ps, busy);
            if (!pg || pg->validAspects == 0 || pg->startPosition != ps ||
                pg->contentEpoch.load() < fe || !twPageWidthUsable(pg.get(), width))
                return;   // not yet: keep the old offset, from old pages
        }
    }

    // THE FLIP. The old stream is the page of the OLD alignment at the old
    // position: the one in hand, or (when the last pull ended on its page's
    // end) the cache's, or the stale page a re-freeze replaced there. In a
    // lead-in the old stream is silence (no page): the fade is then a fade-in.
    uint32_t n = flipFadeFrames_.load(std::memory_order_relaxed);
    fadeOldPage_.reset();
    fadeOldOffset_ = 0;
    if (li == 0) {
        const offset_t ops = twFloorAlign((offset_t) pos, cap);
        // QBX-475 (inv. 28): a flip on epoch 0 (a change of D alone, twlive::
        // backingFlipEpoch) moved no page: EVERY page is of the alignment in
        // force, the one in hand included, so it is the old stream. Testing
        // `epoch < 0` found none and the flip faded the backing in from
        // SILENCE (a latent member's disarm, whose D moves at the tail's end:
        // the re-summed track dipped to 0 and back over the fade).
        auto oldAligned = [&](const std::shared_ptr<twOutputPage> &p) {
            return p && p->validAspects != 0 && p->startPosition == ops &&
                   (fe == 0 || p->contentEpoch.load() < fe) &&
                   twPageWidthUsable(p.get(), width);
        };
        std::shared_ptr<twOutputPage> oldPage;
        if (oldAligned(currentFrozenPage_)) {
            oldPage = currentFrozenPage_;
        } else {
            bool busy = false;
            std::shared_ptr<twOutputPage> p = root->getPageIfExists(ops, busy);
            if (oldAligned(p)) oldPage = p;
            else if (p) {
                std::shared_ptr<twOutputPage> pred = std::atomic_load(&p->stalePredecessor);
                if (oldAligned(pred)) oldPage = pred;
            }
        }
        if (oldPage) {
            fadeOldPage_   = oldPage;
            fadeOldOffset_ = (std::size_t) (pos - (uint64_t) ops);
            // The old page ends where it ends: the fade does not outlast it.
            n = (uint32_t) std::min<uint64_t>(n, (uint64_t) cap - fadeOldOffset_);
        }
    }
    fadeLen_  = n;
    fadeDone_ = 0;
    // QBX-442: A FLIP THAT CARRIES THE PAGE ACROSS AN ARM IS THE ARM SEAM. A
    // latent track's arm moves the root's path latency (the track leaves the
    // root) and so the read-ahead, and the flip lands where the page that
    // drops the arriving track does: the old page (it still HAS the track)
    // fades into the new alignment's (it lacks it). That is QBX-444's seam,
    // made by this fade rather than by the adoption branch, which never sees
    // it (the flip clears the page in hand) - so the pull did not report it,
    // the ring did not restart its fade-in, and the arriving track was summed
    // at full on top of the fading old page: doubled for one crossfade
    // (measured 0.297 against 0.157, live_flip_staying_latent). Reported the
    // same way, so the caller fades the ring in over these same frames.
    if (liveArmSeamEpoch_ != 0 && liveSeamFade_ > 0 && fe >= liveArmSeamEpoch_ &&
        fadeOldPage_ && fadeOldPage_->contentEpoch.load() < liveArmSeamEpoch_) {
        liveArmSeamStarted_ = true;
        liveArmSeamFades_.fetch_add(1, std::memory_order_relaxed);
    }
    // Adopt exactly the target this flip was computed for (pendingReadAhead_
    // may have moved again since; the next batch flips again if so).
    readAhead_.store(pra, std::memory_order_release);
    applyLoopBounds_(pra);
    setRootReadPos_(np);
    // The cursor is re-derived from the new position by updateFrozenPage().
    currentFrozenPage_ = nullptr;
    prevFrozenPage_ = nullptr;
    nextFrozenPage_ = nullptr;   // QBX-464
    pageFrameOffset_ = 0;
    cachedPageValidFrames_ = 0;
    flipHoldEpoch_ = 0;
    lastFlipFade_.store(n, std::memory_order_relaxed);
    readAheadFlips_.fetch_add(1, std::memory_order_relaxed);
    readaheadCv_.notify_one();
}

void AudioEngine::blendFlipFade_(float *dst, std::size_t c, std::size_t n) const {
    const uint32_t N = fadeLen_;
    const float *old = nullptr;
    std::size_t oldValid = 0;
    if (fadeOldPage_) {
        old = fadeOldPage_->channelPtr(twPageClampChannel(*fadeOldPage_, (idx_t) c));
        oldValid = fadeOldPage_->validFrames;
    }
    uint32_t d = fadeDone_;
    for (std::size_t i = 0; i < n && d < N; ++i, ++d) {
        const std::size_t k = fadeOldOffset_ + d;
        const float o = (old && k < oldValid) ? old[k] : 0.0f;
        // o + t(n - o): the linear blend, written so that two EQUAL streams
        // blend to exactly the stream (the usual case: the old pages at the
        // old offset and the new pages at the new one carry the same
        // material, and the flip must not move a single bit of it).
        const float t = (float) d / (float) N;
        dst[i] = o + t * (dst[i] - o);
    }
}

void AudioEngine::configureResampling(uint32_t inRate, uint32_t outRate) {
    // ONE RESAMPLER PER CHANNEL (proposal 36 B5). twResampler is documented as
    // a converter "for a single mono channel" and carries interpolation phase
    // plus an input history buffer, so a shared instance across channels would
    // be a cross-channel smear the day this path stops doing its interpolation
    // inline. The vector is sized here, on the setup path, and never on the RT
    // path — pullBlock only reads it.
    //
    // Honest note for whoever profiles this: the per-block linear interpolation
    // in pullBlock is STATELESS (it recomputes the phase from the block index),
    // so today these objects supply only the rate pair and the passthrough
    // decision. They are the right place for the state the moment the
    // interpolation moves into twResampler::process(), and one object per
    // channel costs a few hundred bytes.
    const std::size_t width = std::max<std::size_t>(1, graphChannels());
    if (resamplers_.size() != width) resamplers_.resize(width);
    for (auto &r : resamplers_) {
        r.configure(inRate, outRate);
        r.reset();
    }
    passthrough_ = resamplers_.empty() ? true : resamplers_[0].isPassthrough();
    rateRatio_ = (inRate > 0) ? ((double)outRate / (double)inRate) : 1.0;

    // Phase 1 perf: Pre-allocate resampling buffers once (avoid malloc per block)
    // Max input frames when downsampling: ceil(maxOutputFrames * invRatio)
    // Assuming max output block is 4096 frames, and worst-case ratio is ~1.1x
    constexpr length_t maxOutputFrames = 4096;
    double invRatio = (rateRatio_ > 0.0) ? (1.0 / rateRatio_) : 1.0;
    length_t maxInputFrames = (length_t)std::ceil(maxOutputFrames * invRatio) + 16;  // +16 for safety
    resampleChannels_ = 0;
    resampleStride_   = 0;
    ensureResampleBuffers(width, (std::size_t) maxInputFrames);
}

std::atomic<std::uint64_t> AudioEngine::rerootHandoffsAdopted_{0};
std::atomic<std::uint64_t> AudioEngine::busyCrossingsServed_{0};
std::atomic<std::uint64_t> AudioEngine::supersededRootDemands_{0};

const std::shared_ptr<twOutputPage> *
AudioEngine::rerootHandoffFor(twComponent *root, offset_t pageStartPos,
                              uint64_t epochNow, idx_t widthNow)
{
    // PULL THREAD, inside the block's pullSeq_ scope (updateFrozenPage). The
    // seq_cst load pairs with the setter's revoke-then-await: a block that
    // reads true here is one the setter waits out before it touches
    // handoffPages_ again, so reading them here races nothing.
    if (!rtHandoffActive_) return nullptr;
    if (!handoffReady_.load(std::memory_order_seq_cst) ||
        handoffRoot_.load(std::memory_order_relaxed) != root) {
        rtHandoffActive_ = false;
        return nullptr;
    }
    for (const auto &pg : handoffPages_) {
        // The fast path's own acceptance, nothing looser.
        if (pg && pg->validAspects != 0 && pg->startPosition == pageStartPos &&
            pg->contentEpoch.load() >= epochNow &&
            twPageWidthUsable(pg.get(), widthNow))
            return &pg;
    }
    // The playhead has left what was handed (or it went stale): from here on
    // the cache is the only source, as before the re-root.
    rtHandoffActive_ = false;
    return nullptr;
}

bool AudioEngine::holdReadaheadPassForTest( int timeoutMs )
{
    std::unique_lock<std::mutex> lk( passHoldMutex_ );
    passHoldAt_.store( 0, std::memory_order_relaxed );
    passHoldState_ = 1;
    passHoldArmed_.store( true, std::memory_order_release );
    readaheadCv_.notify_one();
    return passHoldCv_.wait_for( lk, std::chrono::milliseconds( timeoutMs ),
                                 [this] { return passHoldState_ == 2; } );
}

void AudioEngine::armReadaheadJumpHoldForTest()
{
    std::lock_guard<std::mutex> lk( passHoldMutex_ );
    passHoldAt_.store( 1, std::memory_order_relaxed );
    passHoldState_ = 1;
    passHoldArmed_.store( true, std::memory_order_release );
}

bool AudioEngine::waitReadaheadParkedForTest( int timeoutMs )
{
    std::unique_lock<std::mutex> lk( passHoldMutex_ );
    readaheadCv_.notify_one();
    return passHoldCv_.wait_for( lk, std::chrono::milliseconds( timeoutMs ),
                                 [this] { return passHoldState_ == 2; } );
}

bool AudioEngine::releaseReadaheadPassForTest()
{
    std::lock_guard<std::mutex> lk( passHoldMutex_ );
    passHoldArmed_.store( false, std::memory_order_release );
    const bool wasParked = passHoldState_ == 2;
    passHoldState_ = wasParked ? 3 : 0;
    passHoldCv_.notify_all();
    return wasParked;
}

void AudioEngine::parkPassForTest_()
{
    // Readahead thread. Holds no lock of the graph's while parked: the pass
    // has its root copy and nothing else, exactly as a descheduled one would.
    std::unique_lock<std::mutex> lk( passHoldMutex_ );
    if( passHoldState_ != 1 ) return;
    passHoldArmed_.store( false, std::memory_order_release );
    passHoldState_ = 2;
    passHoldCv_.notify_all();
    passHoldCv_.wait_for( lk, std::chrono::seconds( 10 ),
                          [this] { return passHoldState_ == 3 ||
                                          !readaheadRunning_.load( std::memory_order_relaxed ); } );
    passHoldState_ = 0;
}

std::shared_ptr<twComponent> AudioEngine::frozenRoot() const
{
    std::shared_ptr<twComponent> r = std::atomic_load( &frozenDemandRoot_ );
    return r ? r : synthOutput_;
}

void AudioEngine::setFrozenDemandRoot( const std::shared_ptr<twComponent> &root,
                                      std::shared_ptr<twOutputPage> warmPage,
                                      std::shared_ptr<twOutputPage> warmNextPage )
{
    // Main thread. A no-op when nothing moves, because the drop below is not
    // free: it costs the RT its held page and the readahead its frontier.
    std::shared_ptr<twComponent> old = std::atomic_load( &frozenDemandRoot_ );
    if( old == root ) return;

    // THE HANDOFF (QBX-325, property 8), armed BEFORE the root is published so
    // that the first block to read the new root already finds it. Revoke any
    // earlier one first and wait until no block can still be copying it; only
    // then are handoffPages_ ours to overwrite. If the pull is stalled past the
    // bound the handoff is skipped and the re-root behaves as before it.
    handoffReady_.store( false, std::memory_order_seq_cst );
    bool handoffArmed = false;
    if( warmPage && readaheadThread_.joinable() ) {
        if( pullSeq_.awaitQuiescent() ) {
            handoffPages_[0] = std::move( warmPage );
            handoffPages_[1] = std::move( warmNextPage );
            handoffRoot_.store( root ? root.get() : synthOutput_.get(),
                                std::memory_order_relaxed );
            handoffReady_.store( true, std::memory_order_seq_cst );
            handoffArmed = true;
        } else {
            TW_LOGW( "playback", "[PLAYBACK] re-root handoff skipped: the pull did "
                     "not leave its block within the bound (QBX-325)" );
        }
    }

    // PUBLISH (QBX-287; CONTRACT "The frozen lane RE-ROOTS", property 6). The
    // owning handle first, for the readahead's next pass; then the raw pointer
    // the RT reads once per block; then wait until no block can still be using
    // the old one. Only after that may `old` -- possibly the last owner -- go.
    std::atomic_store( &frozenDemandRoot_, root );
    rtFrozenRoot_.store( root ? root.get() : synthOutput_.get(),
                         std::memory_order_seq_cst );
    // Bounded: a pull that has not finished one block within it is stalled,
    // and the old root is parked rather than freed under that block.
    if( pullSeq_.awaitQuiescent() ) {
        // Everything parked earlier was replaced before this store, so the
        // pull, now past a block boundary after it, cannot hold any of them.
        retiredRoots_.clear();
        // Likewise a revoked handoff: no block still to come reads it.
        if( !handoffArmed ) { handoffPages_[0].reset(); handoffPages_[1].reset(); }
    } else {
        TW_LOGW( "playback", "[PLAYBACK] frozen-root swap: the pull did not leave "
                 "its block within the bound; the old root is kept alive until a "
                 "later swap or the engine's end (QBX-287)" );
        if( old ) retiredRoots_.push_back( std::move( old ) );
    }
    old.reset();

    TW_LOGI( "playback", "[PLAYBACK] frozen lane re-rooted %s the master chain "
             "(proposal 45 AC3.1 / D4b option 1)%s",
             root ? "BELOW" : "back ABOVE",
             readaheadThread_.joinable() ? "" : " before the readahead started" );

    // AN ENGINE WHOSE READAHEAD HAS NOT STARTED holds no page and no frontier,
    // so there is nothing to drop -- and raising the seek here would be WRONG:
    // twSpeaker installs the root before its seekTo(locator), and a pending
    // seek to the pre-seek currentPos_ would then pull the playhead back to 0
    // on the first block (QBX-275).
    if( !readaheadThread_.joinable() ) return;

    // THE HELD PAGE AND THE FRONTIER BELONG TO THE OLD ROOT, and neither is
    // ours to clear from here: currentFrozenPage_ is the PULL thread's and
    // readaheadComputedUpTo_ is the readahead thread's. Reuse the one seam that
    // already means "both of you, restart from this position" -- the pending
    // seek a locator jump raises. The pull adopts it on its next block (drops
    // the held page, resets the resamplers) and the readahead sees the
    // currentPos_ store on its next tick and rebuilds its chain from there.
    //
    // Without this the RT would go on serving REWIRE pages -- the whole
    // arrangement, master chain included -- while the readahead filled the
    // MIXER's, which is the doubling this re-rooting exists to prevent, with
    // the two lanes disagreeing about what a page at a position even contains.
    // TIMELINE, as every seek target is (proposal 60 M6): the re-root's
    // seek adopts the read-ahead of the NEW root (twSpeaker sets it first).
    seekSeq_.fetch_add( 1, std::memory_order_acq_rel );   // QBX-538: untracked
    seekTarget_.store( currentPosition(), std::memory_order_release );
    seekTicket_.store( 0, std::memory_order_release );
    seekSeq_.fetch_add( 1, std::memory_order_acq_rel );
    seekPending_.store( true, std::memory_order_release );
    readaheadCv_.notify_one();
}

PlaybackState AudioEngine::startPlayback() {
    // Phase 6b: Delay playback start until readahead has built minimum buffer
    // The readahead thread's frontiers, read once each (QBX-298: they were plain
    // uint64_t and this is the main thread). Acquire pairs with the readahead's
    // release store, which it makes only after the page is confirmed frozen.
    const uint64_t readaheadPos = readaheadComputedUpTo_.load(std::memory_order_acquire);
    const uint64_t postWrapPos = readaheadPostWrapComputedUpTo_.load(std::memory_order_acquire);
    uint64_t playPos = currentPos_.load(std::memory_order_relaxed);

    // fix/loop-behaviour, issue h: WHILE CYCLING, readaheadComputedUpTo_ is
    // capped near loopEnd_ (range A never freezes pages PAST the wrap that
    // could never play — the whole point of H1), so it can UNDERSHOOT
    // `playPos + minBufferFrames_` forever whenever the loop is shorter than
    // the priming window, even once the readahead has genuinely finished
    // everything there is to freeze for this pass. The buffer this check
    // means to measure is "how much upcoming material is ready", which while
    // cycling is the rest of THIS pass PLUS whatever range B has already
    // pre-fetched of the NEXT one — not a single linear difference.
    uint64_t covered = (readaheadPos > playPos) ? (readaheadPos - playPos) : 0;
    if (cycleEnabled_.load(std::memory_order_relaxed)) {
        const uint64_t ls = loopStart_.load(std::memory_order_relaxed);
        const uint64_t le = loopEnd_.load(std::memory_order_relaxed);
        if (le > ls) {
            const uint64_t cap = std::min(readaheadPos, le);
            const uint64_t thisPass = (cap > playPos) ? (cap - playPos) : 0;
            const uint64_t nextPass = (postWrapPos > ls) ? (postWrapPos - ls) : 0;
            covered = thisPass + nextPass;
        }
    }

    if (covered >= minBufferFrames_) {
        // Sufficient buffer built; transition to PLAYING
        playbackState_.store(PlaybackState::PLAYING, std::memory_order_release);
        TW_LOGI( "playback", "[PLAYBACK] Minimum buffer reached (%.1f sec), starting playback",
                (double)minBufferFrames_ / 48000.0 );
        // Signal twSpeaker that playback is ready
        playbackReadyCv_.notify_all();
        return PlaybackState::PLAYING;
    }

    // Not ready; stay in BUFFERING
    playbackState_.store(PlaybackState::BUFFERING, std::memory_order_release);
    if (readaheadPos == 0) {
        TW_LOGD( "playback", "[PLAYBACK] Waiting for readahead to build buffer... (need %.1f sec)",
                (double)minBufferFrames_ / 48000.0 );
    }
    return PlaybackState::BUFFERING;
}

PlaybackState AudioEngine::getPlaybackState() const {
    return playbackState_.load(std::memory_order_acquire);
}

const char *AudioEngine::pageLookupName(PageLookup l) {
    switch (l) {
    case PageLookup::None:           return "none";
    case PageLookup::Held:           return "held";
    case PageLookup::Handed:         return "handed";
    case PageLookup::Found:          return "found";
    case PageLookup::StaleHeld:      return "stale-held";
    case PageLookup::StaleFallback:  return "stale-fallback";
    case PageLookup::MissBusy:       return "MISS-lock-busy";
    case PageLookup::MissAbsent:     return "MISS-absent";
    case PageLookup::MissNotCurrent: return "MISS-not-current";
    }
    return "?";
}

const char *AudioEngine::pullExitName(PullExit e) {
    switch (e) {
    case PullExit::None:     return "none";
    case PullExit::Full:     return "full";
    case PullExit::NoPage:   return "SHORT-no-page";
    case PullExit::Frontier: return "SHORT-frontier";
    case PullExit::Other:    return "SHORT-other";
    }
    return "?";
}

AudioEngine::StartPageProbe AudioEngine::probeStartPage() const {
    StartPageProbe p;
    p.pos      = currentPos_.load(std::memory_order_relaxed);
    p.frontier = readaheadComputedUpTo_.load(std::memory_order_acquire);
    const std::shared_ptr<twComponent> root = frozenRoot();
    if (!root) return p;
    p.haveRoot = true;
    const uint64_t pageSize = twOutputPage::FRAME_CAPACITY;
    p.pageStart = (uint64_t) twFloorAlign((offset_t) p.pos, (offset_t) pageSize);
    // THE BLOCKING READER, never the RT's try-lock: this answers "is it
    // there", not "could I get the lock this instant" (QBX-223).
    const auto run = root->getPagesInRange((offset_t) p.pageStart,
                                           (offset_t) (p.pageStart + pageSize));
    for (const auto &pg : run) {
        if (!pg || (uint64_t) pg->startPosition != p.pageStart) continue;
        p.present      = true;
        p.valid        = pg->validAspects != 0;
        p.epochCurrent = pg->contentEpoch.load() >= root->contentEpochNow();
        p.startMatches = true;
        break;
    }
    return p;
}

void AudioEngine::startReadahead() {
    // Ensure no prior thread is running
    stopReadahead();

    // Reset state and start new thread
    readaheadRunning_ = true;
    readaheadPrevPage_ = nullptr;
    readaheadComputedUpTo_.store(0, std::memory_order_release);
    readaheadThread_ = std::thread([this] { readaheadLoop(); });
}

void AudioEngine::stopReadahead() {
    if (!readaheadThread_.joinable()) return;

    readaheadRunning_ = false;
    readaheadCv_.notify_all();
    { std::lock_guard<std::mutex> lk( passHoldMutex_ ); passHoldCv_.notify_all(); }
    readaheadThread_.join();
}

void AudioEngine::readaheadLoop() {
    // A raw std::thread: Qt-free by THREADING rule 1, checkable under
    // watch-qt-free / assert-qt-free (QBX-305) for everything the readahead thread runs.
    twQtFreeScope qtFree;
    constexpr int READAHEAD_PAGES = 3;  // Minimum lookahead; actual count grows to cover minBufferFrames_
    const uint64_t pageSize = twOutputPage::FRAME_CAPACITY;
    static int readaheadLogCounter = 0;
    uint64_t lastPlayheadPage = UINT64_MAX;  // playhead page seen last iteration

    // THE FIRST PASS RUNS IMMEDIATELY. The wait used to be unconditional at
    // the top, so `readaheadComputedUpTo_` stayed at its post-reset 0 for at
    // least 20 ms after `startReadahead()` however warm the pages were — and
    // `startPlayback()` reads exactly that frontier, so a start whose pages
    // were ALL already frozen still could not report PLAYING on the first
    // poll. It is skipped only on the first iteration; every `continue` below
    // still lands on a wait, so this cannot become a spin.
    bool firstPass = true;
    std::weak_ptr<twComponent> lastRoot;   // the previous pass's root (QBX-287)
    bool firstRoot = true;
    while (readaheadRunning_.load(std::memory_order_relaxed)) {
        std::unique_lock<std::mutex> lk(readaheadMutex_);
        if (!firstPass) readaheadCv_.wait_for(lk, std::chrono::milliseconds(20));
        firstPass = false;
        lk.unlock();

        // THE ROOT, ONCE PER PASS (QBX-287): one owning copy, so a swap on the
        // main thread mid-pass cannot split this pass across two roots, and
        // the root cannot die under it. Not the RT, so atomic_load's hidden
        // lock is acceptable here; and if this copy turns out to be the last
        // one, the root is destroyed on this thread, never on the RT.
        const std::shared_ptr<twComponent> root = frozenRoot();
        if (!root || !readaheadRunning_.load(std::memory_order_relaxed)) continue;
        if (passHoldArmed_.load(std::memory_order_acquire) &&
            passHoldAt_.load(std::memory_order_relaxed) == 0) parkPassForTest_();

        uint64_t currentPos = currentPos_.load(std::memory_order_relaxed);
        offset_t pageStart = twFloorAlign( (offset_t) currentPos, (offset_t) pageSize );

        // THE RESTARTED FRONTIER IS PROBED, NOT ASSUMED (QBX-320, QBX-325;
        // QBX-483 for the jump). Where the chain restarts at the playhead's
        // page - a new root, or a playhead JUMP (a seek, a jump past the
        // frontier) - the frontier is stored ONCE, at the end of the
        // CONTIGUOUS run of current pages from the playhead's page, and at
        // pageStart only when that run is empty: never a dip below what is
        // confirmed frozen. Its readers (startPlayback()'s priming gate, the
        // read-ahead flip, and until QBX-483 pullBlock() itself) read it as
        // "not frozen beyond here", and a frontier stored at pageStart, behind
        // a playhead whose page IS frozen and current, stays there until the
        // window loop below raises it again, page by page; on a loaded box
        // that is a whole callback later. Read with the blocking reader:
        // this is not the RT, and a missed try-lock would be the same dip.
        // `lastCurrent` is the run's last page: the predecessor the window
        // loop would have chained from had it walked the run itself.
        auto probeRestartFrontier = [&](std::shared_ptr<twOutputPage> &lastCurrent) -> uint64_t {
            const uint64_t epochNow = root->contentEpochNow();
            uint64_t restartAt = (uint64_t) pageStart;
            lastCurrent = nullptr;
            const auto run = root->getPagesInRange(
                pageStart, pageStart + (offset_t) (READAHEAD_PAGES * pageSize));
            for (int i = 0; i < READAHEAD_PAGES; ++i) {
                std::shared_ptr<twOutputPage> pg;
                for (const auto &c : run)
                    if (c && (uint64_t) c->startPosition == restartAt) { pg = c; break; }
                if (!pg || pg->validAspects == 0 || pg->contentEpoch.load() < epochNow)
                    break;
                lastCurrent = pg;
                restartAt += pageSize;
            }
            return restartAt;
        };
        // A NEW ROOT RESTARTS THE CHAIN. The frontier, the predecessor pages and
        // the in-flight demands were all built against the previous root, and
        // the seek seam the setter raises only moves the playhead -- to where it
        // already is, so the jump detector below never fires for it. Without
        // this a demand for the OLD root, issued at a coincidentally equal
        // content epoch, counted as covering the new root's window. Compared by
        // control block through a weak_ptr, so a freed root's address being
        // reused cannot hide a change.
        const bool rootChanged = lastRoot.owner_before(root) || root.owner_before(lastRoot);
        if (rootChanged && !firstRoot) {
            // THE RESTARTED FRONTIER IS PROBED, NOT ASSUMED (QBX-320). It used
            // to be stored as `pageStart` -- at or BEHIND the playhead -- and
            // only raised again by the window loop below. Between those two
            // stores pullBlock()'s `readaheadPos > pos` test failed (until
            // QBX-483 removed it), and a callback landing there played a block
            // of silence and stalled the transport clock, however warm the new
            // root's pages were (twSpeaker
            // warms them before it publishes a re-root). So the frontier
            // restarts at the end of the CONTIGUOUS run of the new root's
            // current pages from the playhead's page, and at pageStart only
            // when that run is empty -- one store, never a dip.
            //
            // READ WITH THE BLOCKING READER (QBX-325). This probe used
            // getPageIfExists(), the RT's try-lock, which answers "no page"
            // whenever another thread holds the cache lock -- under load, the
            // demand workers freezing this very root. A probe that misses the
            // warmed pages stores the frontier at pageStart, behind the
            // playhead, and the pull's frontier test then underruns a WARM
            // re-root for a block. This is not the RT: it may wait out the
            // short critical section (twcomponent.h, QBX-223).
            std::shared_ptr<twOutputPage> lastCurrent;
            const uint64_t restartAt = probeRestartFrontier(lastCurrent);
            TW_LOGI( "playback", "[READAHEAD] Frozen root changed: restarting chain at page %llu "
                    "(frontier was %llu, restarts at %llu)",
                    (unsigned long long)pageStart, (unsigned long long)readaheadComputedUpTo_.load(std::memory_order_relaxed),
                    (unsigned long long)restartAt );
            readaheadPrevPage_ = lastCurrent;
            readaheadComputedUpTo_.store(restartAt, std::memory_order_release);
            readaheadPostWrapPrevPage_ = nullptr;
            readaheadPostWrapComputedUpTo_.store(0, std::memory_order_release);
            pendingDemand_.reset();
            pendingDemand2_.reset();
        }
        lastRoot = root;
        firstRoot = false;

        // THE PASS'S ROOT MAY BE SUPERSEDED BEFORE ITS DEMAND (QBX-336). The
        // copy above is taken once per pass, and a pass descheduled after it
        // would otherwise demand the OLD root after a re-root has been
        // published. Into a Closure that is the rewire, ABOVE the master
        // chain: SLiveMonitor has by then retired the master lane's queued
        // nodes and made its processors live-owned, so the nodes this demand
        // plans are ones no retirement saw, and a worker freezing them runs
        // the pump's processors (liveOwnedRefusals 3-4, about once in 40-340
        // runs of reroot_warm_stale under load). The scheduler asks this
        // under its expansion lock, which is the only place the answer cannot
        // go stale before the nodes exist (CONTRACT "The frozen lane
        // RE-ROOTS", property 10). Refused, the pass ends; the next one,
        // 20 ms later, copies the published root and restarts its chain.
        //
        // Compared through rtFrozenRoot_, the raw pointer the setter stores
        // right after the owning handle and before it returns: no refcount is
        // taken under the scheduler's lock, so the comparison can never be the
        // last owner of a root and destroy a subgraph there.
        const std::function<bool()> stillOurRoot = [this, raw = root.get()] {
            return rtFrozenRoot_.load(std::memory_order_seq_cst) == raw;
        };
        auto noteSupersededDemand = [](uint64_t pos) {
            supersededRootDemands_.fetch_add(1, std::memory_order_relaxed);
            TW_LOGI( "playback", "[READAHEAD] demand at %llu refused: the root this pass "
                     "copied is no longer the published one (QBX-336)",
                     (unsigned long long) pos );
        };

        // fix/loop-behaviour, issue h. Loop state, read once per tick so the
        // wrap detector and the two-range window below agree on the same
        // snapshot (a boundary changing mid-tick would desync them).
        const bool cyclingNow = cycleEnabled_.load(std::memory_order_relaxed);
        const uint64_t loopStartNow = loopStart_.load(std::memory_order_relaxed);
        const uint64_t loopEndNow = loopEnd_.load(std::memory_order_relaxed);
        const bool loopValidNow = cyclingNow && loopEndNow > loopStartNow;
        const uint64_t loopStartPage = loopValidNow
            ? (uint64_t) twFloorAlign( (offset_t) loopStartNow, (offset_t) pageSize )
            : 0;

        // Detect a real playhead jump (transport seek or loop wrap): the playhead
        // moved backwards, or past everything we've frozen. During normal playback
        // pageStart advances monotonically and stays at or behind the frontier, so
        // this never fires. (Comparing pageStart against the frontier itself fires
        // on every iteration — the readahead is *supposed* to run ahead.)
        if (lastPlayheadPage != UINT64_MAX &&
            (pageStart < lastPlayheadPage || pageStart > readaheadComputedUpTo_.load(std::memory_order_relaxed))) {
            // A CYCLE WRAP is a jump that lands EXACTLY on the loop-start
            // page while cycling. Unlike a real seek, it was ANTICIPATED —
            // the range-B loop below pre-fetches loop-start pages ahead of
            // time — so the frontier this tick's own pre-fetch already built
            // for THIS pass must not be thrown away with the rest of a
            // "restart from cold" jump. A seek that happens to land on the
            // loop-start page adopts the same pre-fetch, which is harmless:
            // it is still the position the playhead is actually at.
            const bool isWrap = loopValidNow
                && (uint64_t) pageStart == loopStartPage
                && readaheadPostWrapComputedUpTo_.load(std::memory_order_relaxed) > (uint64_t) pageStart;
            if (isWrap) {
                TW_LOGI( "playback", "[READAHEAD] Cycle wrap: page %llu -> %llu, "
                        "adopting pre-fetched frontier %llu (was %llu)",
                        (unsigned long long)lastPlayheadPage, (unsigned long long)pageStart,
                        (unsigned long long)readaheadPostWrapComputedUpTo_.load(std::memory_order_relaxed),
                        (unsigned long long)readaheadComputedUpTo_.load(std::memory_order_relaxed) );
                readaheadPrevPage_ = readaheadPostWrapPrevPage_;
                readaheadComputedUpTo_.store(readaheadPostWrapComputedUpTo_.load(std::memory_order_relaxed), std::memory_order_release);
            } else {

                // The chain restarts at the playhead; the first page frozen from here
                // is a discontinuity, which freezePage() answers with reset()+seekTo().
                //
                // QBX-483 (playback inv. 30): THE JUMP'S FRONTIER IS PROBED TOO
                // (the restart above). It was stored at pageStart, behind the
                // playhead, and only raised again by the window loop - a dip
                // below what is frozen, read by startPlayback(), the read-ahead
                // flip and the window's coverage. (pullBlock() no longer reads
                // the frontier at all.)
                std::shared_ptr<twOutputPage> lastCurrent;
                const uint64_t restartAt = probeRestartFrontier(lastCurrent);
                TW_LOGI( "playback", "[READAHEAD] Playhead jump: page %llu -> %llu (frontier was %llu, "
                        "restarts at %llu), restarting chain",
                        (unsigned long long)lastPlayheadPage, (unsigned long long)pageStart,
                        (unsigned long long)readaheadComputedUpTo_.load(std::memory_order_relaxed),
                        (unsigned long long)restartAt );
                readaheadPrevPage_ = lastCurrent;
                readaheadComputedUpTo_.store(restartAt, std::memory_order_release);
                if (passHoldArmed_.load(std::memory_order_acquire) &&
                    passHoldAt_.load(std::memory_order_relaxed) == 1) parkPassForTest_();
            }
            // Consumed either way: a fresh pre-fetch is earned for whichever
            // wrap comes NEXT, never carried over from one that just happened.
            readaheadPostWrapPrevPage_ = nullptr;
            readaheadPostWrapComputedUpTo_.store(0, std::memory_order_release);
            pendingDemand2_.reset();
        }
        lastPlayheadPage = pageStart;

        // Phase 6b: Skip-ahead optimization
        // Compute up to READAHEAD_PAGES ahead of the current playhead
        constexpr int SKIP_DISTANCE = 5;  // Pages to skip on blocking (Phase 6b confirmed)

        // The window is anchored at the playhead's page start, so a fixed page
        // count under-covers by up to one page depending on where inside the
        // page the playhead sits; startPlayback() needs minBufferFrames_ beyond
        // the playhead itself, so size the window to reach that.
        const uint64_t targetEnd = currentPos + minBufferFrames_;
        int pagesNeeded = (int)((targetEnd - pageStart + pageSize - 1) / pageSize);
        if (pagesNeeded < READAHEAD_PAGES) pagesNeeded = READAHEAD_PAGES;

        // PROPOSAL 60 M8: A RUNNING FLIP NEEDS THE NEW POSITION'S PAGE. When
        // the latency shrank, the new root-read position lies BEHIND the
        // playhead's, possibly in an earlier page the window would never
        // re-freeze, and the RT would wait for it forever. So the window
        // starts at the earlier of the two pages while a flip is pending.
        // Only the window moves: the jump detector above and the frontier
        // keep the playhead's own page.
        uint64_t windowStart = (uint64_t) pageStart;
        {
            // M10: signed, and the playhead's root-read position is currentPos
            // less any lead-in; a new position below 0 needs page 0.
            const int64_t ra  = readAhead_.load(std::memory_order_relaxed);
            const int64_t pra = pendingReadAhead_.load(std::memory_order_acquire);
            if (pra < ra &&
                pendingFlipEpoch_.load(std::memory_order_relaxed) != kAdoptAtSeek) {
                const int64_t rr = (int64_t) currentPos
                                 - (int64_t) leadIn_.load(std::memory_order_relaxed);
                int64_t flipPos = rr - ra + pra;
                if (flipPos < 0) flipPos = 0;
                const uint64_t fps = (uint64_t) twFloorAlign((offset_t) flipPos, (offset_t) pageSize);
                if (fps < windowStart) windowStart = fps;
            }
        }
        const int windowExtra = (int) (((uint64_t) pageStart - windowStart) / pageSize);

        if (!loopValidNow) {
        // NOT CYCLING: the ORIGINAL linear window, byte-for-byte unchanged
        // (issue h, H7 — non-cycle playback stays identical).
        for (int i = 0; i < pagesNeeded + windowExtra; i++) {
            uint64_t pos = windowStart + (uint64_t)i * pageSize;
            // No "already computed" shortcut on the frontier here: an edit can
            // invalidate pages BEHIND readaheadComputedUpTo_ (content epoch
            // bump), and those must be re-frozen. Validity is re-checked per
            // page instead, which self-heals under any edit/playback ordering.
            const uint64_t epochNow = root->contentEpochNow();

            // PROBE, don't allocate. getOrAllocatePage() inserts an empty
            // placeholder for a position that has none, and freezePage() later
            // REUSES that placeholder instead of allocating a fresh page — so
            // the page it replaces is never recorded as stalePredecessor, and
            // the proposal-16 fallback (which is what keeps playback graceful
            // across an edit) has nothing to fall back TO at that position. The
            // readahead only wants to know whether a current page already
            // exists; asking non-destructively is both correct and cheaper.
            auto existing = root->getPageIfExists(pos);
            if (existing && existing->validAspects != 0 &&
                existing->contentEpoch.load() >= epochNow) {
                // Already frozen and current; update prevPage and move on
                readaheadPrevPage_ = existing;
                if (pos + pageSize > readaheadComputedUpTo_.load(std::memory_order_relaxed))
                    readaheadComputedUpTo_.store(pos + pageSize, std::memory_order_release);
                if (readaheadLogCounter++ % 100 == 0) {
                    int64_t gap = (int64_t)readaheadComputedUpTo_.load(std::memory_order_relaxed) - (int64_t)currentPos;
                    TW_LOGW( "playback", "[READAHEAD] Page already exists: computed up to=%llu, playhead=%llu, gap=%.2f sec",
                            readaheadComputedUpTo_.load(std::memory_order_relaxed), currentPos, (double)gap / 48000.0 );
                }
                continue;
            }

            // Proposal 19 dataflow stage 5: with a scheduler, the readahead is
            // a pure DEMAND CONSUMER — it never renders. Demand the remaining
            // contiguous window (pages predecessor-chained within the demand)
            // and re-check on the next tick; the worker pool executes the page
            // DAG. Only NOT-current pages reach this point, so a demand can
            // never re-render a non-caching component out of position order
            // (the stage-4 lesson). The in-flight handle keeps the 20ms tick
            // from re-issuing an identical demand while nodes still execute.
            if (scheduler_) {
                const uint64_t wantEnd =
                    windowStart + (uint64_t)(pagesNeeded + windowExtra) * pageSize;
                // Coverage is positional AND epoch-scoped. A demand issued
                // before an edit was planned against the pre-edit graph, so it
                // can only ever publish pre-edit pages; treating it as "covered"
                // suppressed the re-demand until it happened to finish, and the
                // user went on hearing the old mix for up to a whole readahead
                // window (~4 s at 48 kHz). Superseding it immediately is what
                // makes a delete/mute/solo audible at once. The stale handle is
                // simply dropped — its nodes finish and publish pages that the
                // per-page validity check above then rejects as stale.
                const bool covered = pendingDemand_ && !pendingDemand_->done()
                    && pendingDemandEpoch_ == epochNow
                    && pendingDemandStart_ <= pos && pendingDemandEnd_ >= wantEnd;
                if (!covered) {
                    const int n = (int)((wantEnd - pos) / pageSize);
                    pendingDemand_ = scheduler_->requestGraphPages(
                        root, pos, n, /*priority*/ 9, stillOurRoot);
                    if (pendingDemand_->superseded()) {
                        noteSupersededDemand(pos);
                        pendingDemand_.reset();
                        break;   // the next pass copies the published root
                    }
                    pendingDemandStart_ = pos;
                    pendingDemandEnd_ = wantEnd;
                    pendingDemandEpoch_ = epochNow;
                }
                break;   // frontier advances on later ticks as pages land
            }

            // DEBUG: About to compute page
            auto start = std::chrono::steady_clock::now();
            auto pageStart = std::chrono::high_resolution_clock::now();

            // Compute this page (blocking, may take milliseconds). Via
            // requestPage (Phase 2a): dedups against concurrent revalidation of
            // the same page rather than double-rendering it.
            auto page = root->requestPage(
                pos, nullptr, 0, (length_t)pageSize,
                engineSampleRate_, readaheadPrevPage_);

            auto pageEnd = std::chrono::high_resolution_clock::now();
            auto duration_ms = std::chrono::duration<double, std::milli>(pageEnd -
                pageStart).count();

            TW_LOGD( "playback", "[READAHEAD] Generated page [%llu, %llu) in %.2f ms (%.1f%% of page duration)",
                (unsigned long long) pos,
                (unsigned long long) (pos + pageSize),
                duration_ms,
                (duration_ms / 1370.0) * 100  // 1370ms = 65536 frames at 48kHz
             );

            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();

            if (page && page->validAspects != 0) {
                readaheadPrevPage_ = page;
                // CRITICAL: Only update readaheadComputedUpTo_ AFTER page is confirmed frozen
                // This ensures audio callback never finds validAspects == 0
                if (pos + pageSize > readaheadComputedUpTo_.load(std::memory_order_relaxed))
                    readaheadComputedUpTo_.store(pos + pageSize, std::memory_order_release);

                // DEBUG: Log completed page
                int64_t gap = (int64_t)readaheadComputedUpTo_.load(std::memory_order_relaxed) - (int64_t)currentPos;
                if (readaheadLogCounter++ % 50 == 0 || elapsed > 50) {
                    TW_LOGD( "playback", "[READAHEAD] Froze page at=%llu, computed up to=%llu, playhead=%llu, gap=%.2f sec, time=%.1fms",
                            pos, readaheadComputedUpTo_.load(std::memory_order_relaxed), currentPos, (double)gap / 48000.0, (double)elapsed );
                }
            } else {
                // Phase 6b: Sequential freeze blocked; try skip-ahead with fresh state
                if (readaheadPrevPage_ != nullptr) {
                    uint64_t skipPos = pos + (uint64_t)SKIP_DISTANCE * pageSize;
                    auto start_skip = std::chrono::steady_clock::now();

                    // Try to freeze skip-ahead page with NO prior state (fresh chain)
                    auto skipPage = root->requestPage(
                        skipPos, nullptr, 0, (length_t)pageSize,
                        engineSampleRate_, nullptr);  // Fresh state!

                    auto elapsed_skip = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start_skip).count();

                    if (skipPage && skipPage->validAspects != 0) {
                        // Success: start new independent chain from skipPos
                        readaheadPrevPage_ = skipPage;
                        readaheadComputedUpTo_.store(skipPos + pageSize, std::memory_order_release);
                        TW_LOGD( "playback", "[READAHEAD] Skip-ahead: pos %llu -> %llu (5 pages forward, fresh state), time=%.1fms",
                                pos, skipPos, (double)elapsed_skip );
                        continue;  // Continue loop, next iteration tries skipPos+pageSize
                    }
                }

                // Neither sequential nor skip-ahead worked; give up for now
                if (readaheadLogCounter++ % 10 == 0) {
                    TW_LOGE( "playback", "[READAHEAD] freezePage failed or not frozen at pos=%llu (validAspects=%u), giving up",
                            pos, page ? page->validAspects.load() : 0 );
                }
                break;
            }
        }
        } else {
            // CYCLING (fix/loop-behaviour, issue h). One page-attempt body,
            // shared by range A (the rest of THIS pass) and range B (the
            // START of the next pass, demanded/frozen AHEAD of the wrap —
            // H1), so the two can never drift into two different answers for
            // "is this page current" the way two hand-written copies could.
            // Returns true to keep advancing within the calling range, false
            // to stop it for this tick (a scheduler demand is now in flight,
            // or a legacy freeze blocked/failed).
            auto tryPage = [&]( uint64_t pos, uint64_t windowStart, int windowPages,
                                std::shared_ptr<twOutputPage> &prevPage,
                                std::atomic<uint64_t> &computedUpTo,
                                std::shared_ptr<CaptureRevalidator::GraphDemand> &pending,
                                uint64_t &pendingStart, uint64_t &pendingEnd,
                                uint64_t &pendingEpoch ) -> bool {
                const uint64_t epochNow = root->contentEpochNow();
                auto existing = root->getPageIfExists(pos);
                if (existing && existing->validAspects != 0 &&
                    existing->contentEpoch.load() >= epochNow) {
                    prevPage = existing;
                    if (pos + pageSize > computedUpTo.load(std::memory_order_relaxed))
                        computedUpTo.store(pos + pageSize, std::memory_order_release);
                    return true;
                }
                if (scheduler_) {
                    const uint64_t wantEnd = windowStart + (uint64_t) windowPages * pageSize;
                    const bool covered = pending && !pending->done()
                        && pendingEpoch == epochNow
                        && pendingStart <= pos && pendingEnd >= wantEnd;
                    if (!covered) {
                        const int n = (int)((wantEnd - pos) / pageSize);
                        if (n > 0) {
                            pending = scheduler_->requestGraphPages(
                                root, pos, n, /*priority*/ 9, stillOurRoot);
                            if (pending->superseded()) {
                                noteSupersededDemand(pos);
                                pending.reset();
                                return false;
                            }
                            pendingStart = pos;
                            pendingEnd = wantEnd;
                            pendingEpoch = epochNow;
                        }
                    }
                    return false;   // frontier advances on later ticks as pages land
                }
                // Legacy synchronous path (no scheduler — SMARAGD_REVAL_WORKERS=0).
                auto page = root->requestPage(
                    pos, nullptr, 0, (length_t)pageSize, engineSampleRate_, prevPage);
                if (page && page->validAspects != 0) {
                    prevPage = page;
                    if (pos + pageSize > computedUpTo.load(std::memory_order_relaxed))
                        computedUpTo.store(pos + pageSize, std::memory_order_release);
                    return true;
                }
                if (prevPage != nullptr) {
                    uint64_t skipPos = pos + (uint64_t)SKIP_DISTANCE * pageSize;
                    auto skipPage = root->requestPage(
                        skipPos, nullptr, 0, (length_t)pageSize, engineSampleRate_, nullptr);
                    if (skipPage && skipPage->validAspects != 0) {
                        prevPage = skipPage;
                        computedUpTo.store(skipPos + pageSize, std::memory_order_release);
                        return true;
                    }
                }
                return false;
            };

            // How many of this tick's pagesNeeded pages fall before loopEnd_
            // (range A) versus after the wrap, at loopStart_ (range B). A
            // loop shorter than the window (H4's multi-page loops are the
            // common case, but a short loop is not excluded) simply gives
            // range B more than one wrap's worth of budget; only the FIRST
            // pagesAfterWrap pages from loopStartPage are asked for; the rest
            // of a very short loop is already covered by range A on a later
            // tick once the wrap actually happens.
            uint64_t pagesBeforeWrap = (uint64_t) pagesNeeded;
            if ((uint64_t) pageStart < loopEndNow) {
                const uint64_t framesToWrap = loopEndNow - (uint64_t) pageStart;
                pagesBeforeWrap = (framesToWrap + pageSize - 1) / pageSize;
                if (pagesBeforeWrap > (uint64_t) pagesNeeded)
                    pagesBeforeWrap = (uint64_t) pagesNeeded;
            } else {
                // pageStart is already AT/PAST loopEnd_: this tick's window is
                // entirely post-wrap (the wrap already happened and the jump
                // detector above has re-anchored pageStart at loopStartPage).
                pagesBeforeWrap = 0;
            }
            uint64_t pagesAfterWrap = (uint64_t) pagesNeeded - pagesBeforeWrap;

            // RANGE B MUST REACH WHAT startPlayback() WAITS FOR (QBX-339).
            // The split above shares out a window sized LINEARLY from the
            // playhead's page, but startPlayback() measures LOOP frames: the
            // rest of this pass up to loopEnd_, plus range B's frontier past
            // loopStart_. Two stretches of the linear window count for
            // neither - range A's last page beyond loopEnd_, and the
            // (loopStart_ - loopStartPage) frames range B's first page holds
            // BEFORE the loop - so whenever the loop start is not page-aligned
            // and less than minBufferFrames_ of this pass is left, the window
            // can fall short of the check for good. Measured: cycle
            // 96000..192000 played from 96000 split 2 + 1 pages and covered
            // 96000 + 35072 = 131072 < 144000 on every tick, and twSpeaker
            // stopped the transport after its 10 s priming timeout - the
            // playhead never moved. So range B is sized from the same two
            // terms startPlayback() adds up, never below the linear share.
            {
                const uint64_t thisPassMax =
                    (loopEndNow > currentPos) ? (loopEndNow - currentPos) : 0;
                if (thisPassMax < minBufferFrames_) {
                    const uint64_t postWrapTarget =
                        loopStartNow + (minBufferFrames_ - thisPassMax);
                    const uint64_t pagesForPriming =
                        (postWrapTarget - loopStartPage + pageSize - 1) / pageSize;
                    if (pagesForPriming > pagesAfterWrap)
                        pagesAfterWrap = pagesForPriming;
                }
            }

            // Range A: the rest of this pass, up to loopEnd_. Same state as
            // the non-cycling path (readaheadPrevPage_/readaheadComputedUpTo_/
            // pendingDemand_), so a pass that never reaches the wrap this
            // tick is indistinguishable from ordinary linear playback.
            bool rangeAStopped = false;
            for (uint64_t i = 0; i < pagesBeforeWrap + (uint64_t) windowExtra; i++) {
                const uint64_t pos = windowStart + i * pageSize;
                if (!tryPage( pos, windowStart, pagesNeeded + windowExtra,
                             readaheadPrevPage_, readaheadComputedUpTo_,
                             pendingDemand_, pendingDemandStart_, pendingDemandEnd_,
                             pendingDemandEpoch_ )) {
                    rangeAStopped = true;
                    break;
                }
            }

            // Range B (H1): the LOOP-START pages, pre-fetched ahead of the
            // wrap so they are already current when pullBlock() actually
            // crosses loopEnd_ (H3). Only pursued once range A settled
            // cleanly this tick — a demand already claims this tick's
            // budget, and issuing a second one for a position the playhead
            // has not reached yet would compete with the more urgent one.
            if (!rangeAStopped && pagesAfterWrap > 0) {
                // The chain must start from THIS PASS's real predecessor at
                // loopStartPage when range A's own walk already reached it
                // (a short loop, or a wrap that just happened), never from a
                // stale chain left over from the pre-fetch two wraps ago.
                if (readaheadPostWrapComputedUpTo_.load(std::memory_order_relaxed) <= loopStartPage) {
                    readaheadPostWrapPrevPage_ = nullptr;
                    readaheadPostWrapComputedUpTo_.store(loopStartPage, std::memory_order_release);
                }
                for (uint64_t i = 0; i < pagesAfterWrap; i++) {
                    const uint64_t pos = loopStartPage + i * pageSize;
                    if (pos + pageSize <= readaheadPostWrapComputedUpTo_.load(std::memory_order_relaxed))
                        continue;   // already pre-fetched by an earlier tick
                    if (!tryPage( pos, loopStartPage, (int) pagesAfterWrap,
                                 readaheadPostWrapPrevPage_, readaheadPostWrapComputedUpTo_,
                                 pendingDemand2_, pendingDemandStart2_, pendingDemandEnd2_,
                                 pendingDemandEpoch2_ ))
                        break;
                }
            }
        }
    }
}

}  // namespace audio

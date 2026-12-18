// shared_output — WHOSE render callback a shared output device runs. QBX-456.
//
// PRIVATE header (devices/src/), and SDK-free and Windows-free on purpose, like
// asio_id.h and asio_bufsize.h: it is the part of ASIO's facade sharing that
// can be gated headlessly (`shared_output_test`), because nothing that touches
// a real driver ever runs on Linux or in CI.
//
// THE PROBLEM IT EXISTS FOR
//
// On ASIO every facade shares ONE `AsioDevice` (proposal 35, devices CONTRACT
// inv. 25/31) and that device has ONE render callback. Before QBX-456 the
// callback was simply "whatever was installed last": `AsioBackend` installed
// its callback at setRenderCallback() and re-applied it only at openDevice().
// So the Options dialog's FRESH backend, opened for "Measure round trip", put
// the measurement's callback on the device the speaker was holding open; the
// measurement returned, its stack died, and the speaker's next Play started
// the device with the measurement's lambda still installed. SIGSEGV on the
// driver thread, every time (the author, Windows, a TASCAM US-16x08).
//
// THE RULE (devices CONTRACT, AMENDED BY QBX-456)
//
// The device's callback is not "the last one installed" but a FUNCTION of the
// facades that are registered on it, decided here and nowhere else:
//
//   1. A STARTED facade's callback runs: the most recently started one, if
//      several are started. A started facade with no callback runs SILENCE,
//      never somebody else's callback.
//   2. When no facade is started (the device runs for an input alone, or is
//      stopped), the callback of the facade that most recently SET a non-null
//      one is installed. That is main's behaviour, kept deliberately: a
//      full-duplex loopback run installs its callback, starts the INPUT first
//      (which starts the driver) and relies on its callback running from the
//      device's very first block, because output frame N and input frame N
//      being simultaneous is what makes the counters' difference a latency.
//   3. A facade that clears its callback or goes away takes it with it: the
//      selection is recomputed and the next one is installed (or silence).
//      Nothing a facade registered can outlive the facade on the device.
//
// The device applies the selection through its own install primitive (on ASIO
// the gated swap in `AsioDevice`), and only when the selection CHANGED.
//
// `SharedDeviceOutput<Device>` is the facade half — what `AsioBackend` does at
// open/close/start/stop/setRenderCallback — written against a Device concept
// so the same code runs over a fake in the test:
//
//   int  startRef();  int stopRef();                    // the refcount
//   void setOutputCallback(const void *owner, RenderCallback cb);
//   void setOutputStarted(const void *owner, bool started);
//   void removeOutput(const void *owner);

#pragma once

#include "tw/devices/audio_backend.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace audio {

// The selection. NOT thread-safe: the device calls it under its own control
// lock (AsioDevice::stateMutex_), never from the callback.
class SharedRenderSlot {
public:
    using Owner = const void *;

    // A facade's callback. Null CLEARS it (the facade stays registered).
    void set(Owner o, RenderCallback cb)
    {
        Entry &e = entry_(o);
        e.cb  = std::move(cb);
        e.gen = ++gen_;
        if (e.cb) e.seq = ++seq_;
    }

    void setStarted(Owner o, bool started)
    {
        Entry &e = entry_(o);
        if (started && !e.started) e.seq = ++seq_;
        e.started = started;
    }

    void remove(Owner o)
    {
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
            if (it->owner == o) { entries_.erase(it); return; }
    }

    // Who the rule above selects, or nullptr for silence.
    Owner selectedOwner() const
    {
        const Entry *e = selected_();
        return e ? e->owner : nullptr;
    }

    bool registered(Owner o) const
    {
        for (const Entry &e : entries_) if (e.owner == o) return true;
        return false;
    }

    std::size_t size() const { return entries_.size(); }

    // Hand `install` the selected callback (an empty one for silence) if the
    // selection differs from what was handed over last time. Returns whether
    // it called `install`.
    template <class Install>
    bool reconcile(Install &&install)
    {
        const Entry *e = selected_();
        const Owner        o = e ? e->owner : nullptr;
        const std::uint64_t g = e ? e->gen : 0;
        if (o == installedOwner_ && g == installedGen_) return false;
        install(e ? e->cb : RenderCallback{});
        installedOwner_ = o;
        installedGen_   = g;
        return true;
    }

private:
    struct Entry {
        Owner          owner = nullptr;
        RenderCallback cb;
        bool           started = false;
        std::uint64_t  seq = 0;   // recency: bumped by a start and a non-null set
        std::uint64_t  gen = 0;   // identity of the callback: bumped by every set
    };

    Entry &entry_(Owner o)
    {
        for (Entry &e : entries_) if (e.owner == o) return e;
        entries_.push_back(Entry{});
        entries_.back().owner = o;
        return entries_.back();
    }

    const Entry *selected_() const
    {
        const Entry *best = nullptr;
        for (const Entry &e : entries_)              // rule 1: a started facade
            if (e.started && (!best || e.seq > best->seq)) best = &e;
        if (best) return best;
        for (const Entry &e : entries_)              // rule 2: the latest setter
            if (e.cb && (!best || e.seq > best->seq)) best = &e;
        return best;
    }

    std::vector<Entry> entries_;
    std::uint64_t      seq_ = 0;
    std::uint64_t      gen_ = 0;
    Owner              installedOwner_ = nullptr;
    std::uint64_t      installedGen_   = 0;
};

// The facade half. NOT thread-safe: the owning backend serialises it under its
// own mutex. Its own address is the owner token it registers under.
template <class Device>
class SharedDeviceOutput {
public:
    SharedDeviceOutput() = default;
    SharedDeviceOutput(const SharedDeviceOutput &) = delete;
    SharedDeviceOutput &operator=(const SharedDeviceOutput &) = delete;
    ~SharedDeviceOutput() { detach(); }

    // At openDevice: register on the device, carrying a callback set before the
    // open (WinMultiBackend sets it before it routes, twSpeaker after).
    void attach(std::shared_ptr<Device> dev)
    {
        detach();
        device_ = std::move(dev);
        if (device_ && callback_) device_->setOutputCallback(this, callback_);
    }

    // At closeDevice: stop if this facade started the device, then leave it.
    // Leaving REMOVES this facade's callback from the device (rule 3), which is
    // what keeps a closed facade's lambda from running at somebody else's
    // start.
    void detach()
    {
        if (!device_) return;
        stop();
        device_->removeOutput(this);
        device_.reset();
    }

    // THIS facade's callback is the one that runs once it has started (rule
    // 1). Marked started BEFORE startRef, so when the refcount is 0 the
    // callback is swapped while the stream is still stopped (asio_device.h).
    int start()
    {
        if (!device_) return -1;
        if (startedHere_) return 0;
        device_->setOutputStarted(this, true);
        if (device_->startRef() != 0) {
            device_->setOutputStarted(this, false);
            return -1;
        }
        startedHere_ = true;
        return 0;
    }

    // stopRef FIRST, so when this was the last reference the selection changes
    // with the stream stopped; when another facade still holds the device, its
    // callback (or silence) takes over through the device's gated swap.
    int stop()
    {
        if (!device_ || !startedHere_) return 0;
        device_->stopRef();
        device_->setOutputStarted(this, false);
        startedHere_ = false;
        return 0;
    }

    void setCallback(RenderCallback cb)
    {
        callback_ = cb;
        if (device_) device_->setOutputCallback(this, std::move(cb));
    }

    bool started() const { return startedHere_; }
    const std::shared_ptr<Device> &device() const { return device_; }

private:
    std::shared_ptr<Device> device_;
    RenderCallback          callback_;
    bool                    startedHere_ = false;
};

}  // namespace audio

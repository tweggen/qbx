// asio_backend — see asio_backend.h. Proposal 35, Phase 2.

#include "asio_backend.h"

#include "asio_driver_list.h"
#include "asio_id.h"

#include "tw/core/twlog.h"

namespace audio {

AsioBackend::~AsioBackend()
{
    closeDevice();
}

int AsioBackend::openDevice(const std::string &deviceName, std::uint32_t preferredRate)
{
    std::lock_guard<std::mutex> lk(mutex_);
    error_.clear();

    // The dispatcher strips the `asio:` prefix, but openDevice is also
    // reachable directly (tools, tests), so parse defensively: a prefixed id
    // arriving here must not be looked up verbatim as a driver name.
    const ParsedDeviceId p = parseDeviceId(deviceName);
    const std::string native =
        (p.kind == DeviceIdKind::Asio) ? p.native
        : (deviceName == "default" ? std::string() : deviceName);

    if (const std::shared_ptr<AsioDevice> &cur = out_.device()) {
        // A double open is a no-op with a warning, which is exactly what
        // WASAPIBackend does — and it is not reachable from the app:
        // `twSpeaker::setOutputDevice` only records the id ("takes effect on
        // next startOutput"), so a device switch always passes through a
        // close. Deliberately NOT "close and re-acquire the other driver":
        // that path has no way to be tested on a one-driver machine, and
        // silently diverging from the WASAPI sibling would be worse than
        // matching it.
        TW_LOGW("devices", "AsioBackend::openDevice: already open ('%s'); ignoring the "
                           "request for '%s'",
                cur->info().name.c_str(), deviceName.c_str());
        return 0;
    }

    std::shared_ptr<AsioDevice> dev = AsioDevice::acquire(native, preferredRate, &error_);
    if (!dev) {
        if (error_.empty()) error_ = AsioDevice::lastError();
        TW_LOGE("devices", "AsioBackend::openDevice('%s') failed: %s",
                deviceName.c_str(), error_.c_str());
        return -1;
    }

    // Registers this facade (and a callback set before the open) on the
    // shared device. It does NOT make that callback the running one when
    // another facade has the device started (QBX-456): a facade's callback
    // runs once THAT facade starts.
    out_.attach(std::move(dev));
    return 0;
}

int AsioBackend::closeDevice()
{
    std::lock_guard<std::mutex> lk(mutex_);
    // Stops this facade's start reference if it holds one, removes its
    // callback from the device (QBX-456: a closed facade's callback never runs
    // again) and drops the shared_ptr. The DEVICE goes away when the last
    // facade lets go, which is what keeps a recording alive across a playback
    // stop on the same driver (Phase 3).
    out_.detach();
    return 0;
}

int AsioBackend::startOutput()
{
    std::lock_guard<std::mutex> lk(mutex_);
    // THIS facade's callback becomes the one the device runs, installed BEFORE
    // the start reference so that a start from refcount 0 swaps it with the
    // stream stopped (QBX-456). Before, the device ran whatever was installed
    // last — a closed loopback measurement's stack lambda included.
    return out_.start();
}

int AsioBackend::stopOutput()
{
    std::lock_guard<std::mutex> lk(mutex_);
    // AsioDevice::stopRef fences the callbacks when the refcount reaches zero,
    // which is what preserves the "no callback in flight or forthcoming after
    // return" invariant every AudioBackend caller relies on. There is no
    // thread to join: the callback thread belongs to the driver.
    return out_.stop();
}

bool AsioBackend::isRunning() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return out_.device() && out_.started() && out_.device()->isRunning();
}

void AsioBackend::setRenderCallback(RenderCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    out_.setCallback(std::move(cb));
}

AudioConfig AsioBackend::getConfig() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (!out_.device()) return AudioConfig{};
    return out_.device()->outputConfig();
}

std::vector<std::uint32_t> AsioBackend::supportedRates() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (!out_.device()) return {};
    return out_.device()->supportedRates();
}

std::vector<std::uint32_t> AsioBackend::getAvailableBufferSizes() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (!out_.device()) return {};
    return out_.device()->availableBufferSizes();
}

int AsioBackend::setBufferSize(std::uint32_t frameCount)
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (!out_.device()) return -1;
    return out_.device()->setBufferSize(frameCount);
}

int AsioBackend::openControlPanel()
{
    // NOT under mutex_: the call is modal and can sit there for as long as the
    // user leaves the window open. Taking a copy of the shared_ptr is enough —
    // it keeps the device alive — and holding the facade's lock for minutes
    // would block every query the UI makes while the panel is up.
    std::shared_ptr<AsioDevice> dev;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        dev = out_.device();
    }
    if (!dev) return -1;
    return dev->openControlPanel();
}

std::vector<AudioDeviceInfo> AsioBackend::enumerateDevices() const
{
    // REGISTRY ONLY — no driver is loaded to fill this list. Loading each one
    // would run ASIO4ALL-style splash panels and licence nags just to populate
    // a combo box, and on a machine with a driver another app is holding it
    // would fail for reasons that say nothing about whether the user can pick
    // it. `sampleRate` is therefore 0 ("unknown"), which is what the field
    // already means elsewhere.
    std::vector<AudioDeviceInfo> out;
    for (const AsioDriverEntry &e : scanAsioDrivers()) {
        AudioDeviceInfo d;
        d.id         = makeDeviceId(DeviceIdKind::Asio, e.clsid);
        d.name       = e.description.empty() ? e.name : e.description;
        d.sampleRate = 0;
        out.push_back(d);
    }
    return out;
}

}  // namespace audio

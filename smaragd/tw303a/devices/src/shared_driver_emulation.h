#ifndef _TW_SHARED_DRIVER_EMULATION_H_
#define _TW_SHARED_DRIVER_EMULATION_H_

#include <cstdint>

namespace audio {

// THE ASIO DEMAND-DRIVEN INPUT CHANNEL SET, EMULATED FOR A HEADLESS RUN
// (QBX-465, devices inv. 32).
//
// An ASIO driver is ONE device for input and output (AsioDevice is shared and
// refcounted), it opens only the input channels somebody asked for -- input 0
// alone when nobody has -- and it can change that set only while it is
// STOPPED: a request made while the output (or the input) runs it is DEFERRED
// to the next driver start (AsioDevice::requestInputChannels returns 1). A
// channel the set does not hold never reaches the stream.
//
// No backend in the suite behaved like that, so every defect of the form "the
// live lane asked for the channel too late" passed on Linux and was silent on
// Windows. With SMARAGD_AUDIO_INPUT_DEMAND_CHANNELS=1 the FILE input and the
// CAPTURE output share one process-wide emulated driver with exactly those
// rules, and the file input delivers SILENCE on every channel outside the open
// set. Off (the default), nothing here is consulted and both backends behave
// as they always did.
namespace shareddriver {

bool enabled();
// CaptureBackend::startOutput / stopOutput (only on a real edge).
void outputStarted();
void outputStopped();

}  // namespace shareddriver
}  // namespace audio

#endif // _TW_SHARED_DRIVER_EMULATION_H_

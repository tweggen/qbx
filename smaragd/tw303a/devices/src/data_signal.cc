#include "tw/devices/data_signal.h"

#if defined(_WIN32)
#  include <windows.h>
#elif defined(__APPLE__)
#  include <dispatch/dispatch.h>
#else
#  include <cerrno>
#  include <ctime>
#  include <semaphore.h>
#endif

namespace audio {

#if defined(_WIN32)

// An AUTO-RESET event: SetEvent leaves it signalled until one wait consumes
// it, so a post made before the wait is not lost, and several posts collapse
// into one wake (the caller drains the ring, so one is all it needs).
DataSignal::DataSignal() { h_ = CreateEventW(nullptr, FALSE, FALSE, nullptr); }
DataSignal::~DataSignal() { if (h_) CloseHandle((HANDLE) h_); }
void DataSignal::post() { if (h_) SetEvent((HANDLE) h_); }
bool DataSignal::waitFor(std::int64_t timeoutNs)
{
    if (!h_) return false;
    // Rounded UP to whole milliseconds: the timeout is only the fallback, the
    // wake is the event, so the 15.6 ms tick rounding it may suffer does not
    // decide when a delivered block is seen.
    const std::int64_t ms = timeoutNs <= 0 ? 0 : (timeoutNs + 999999) / 1000000;
    return WaitForSingleObject((HANDLE) h_, (DWORD) ms) == WAIT_OBJECT_0;
}

#elif defined(__APPLE__)

DataSignal::DataSignal() { h_ = (void *) dispatch_semaphore_create(0); }
DataSignal::~DataSignal()
{
    if (h_) dispatch_release((dispatch_semaphore_t) h_);
}
void DataSignal::post()
{
    if (h_) dispatch_semaphore_signal((dispatch_semaphore_t) h_);
}
bool DataSignal::waitFor(std::int64_t timeoutNs)
{
    if (!h_) return false;
    dispatch_semaphore_t s = (dispatch_semaphore_t) h_;
    const bool got = dispatch_semaphore_wait(
                         s, dispatch_time(DISPATCH_TIME_NOW, timeoutNs > 0 ? timeoutNs : 0)) == 0;
    if (got)   // collapse the posts that piled up into this one wake
        while (dispatch_semaphore_wait(s, DISPATCH_TIME_NOW) == 0) {}
    return got;
}

#else

static_assert(sizeof(sem_t) <= 64, "DataSignal: sem_t does not fit its storage");

DataSignal::DataSignal()
{
    ok_ = sem_init((sem_t *) sem_, 0, 0) == 0;
    h_  = ok_ ? (void *) sem_ : nullptr;
}
DataSignal::~DataSignal() { if (ok_) sem_destroy((sem_t *) sem_); }
void DataSignal::post() { if (ok_) sem_post((sem_t *) sem_); }
bool DataSignal::waitFor(std::int64_t timeoutNs)
{
    if (!ok_) return false;
    sem_t *s = (sem_t *) sem_;
    if (timeoutNs < 0) timeoutNs = 0;
    timespec ts{};
#if defined(__GLIBC__) && ( __GLIBC__ > 2 || ( __GLIBC__ == 2 && __GLIBC_MINOR__ >= 30 ) )
    // CLOCK_MONOTONIC, so a wall-clock step cannot stretch or cut the wait.
    clock_gettime(CLOCK_MONOTONIC, &ts);
#   define TW_SEM_WAIT(s, ts) sem_clockwait((s), CLOCK_MONOTONIC, (ts))
#else
    clock_gettime(CLOCK_REALTIME, &ts);
#   define TW_SEM_WAIT(s, ts) sem_timedwait((s), (ts))
#endif
    const std::int64_t ns = (std::int64_t) ts.tv_nsec + timeoutNs;
    ts.tv_sec  += (time_t)(ns / 1000000000LL);
    ts.tv_nsec  = (long)(ns % 1000000000LL);
    int rc;
    do { rc = TW_SEM_WAIT(s, &ts); } while (rc != 0 && errno == EINTR);
#undef TW_SEM_WAIT
    if (rc != 0) return false;
    while (sem_trywait(s) == 0) {}   // collapse the posts that piled up
    return true;
}

#endif

}  // namespace audio

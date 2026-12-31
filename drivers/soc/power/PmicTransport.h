// SPDX-License-Identifier: BSD-2-Clause-Patent
// PMIC GLINK session transport shared by battery owners. One owner per board.
#pragma once
namespace erhaipower {

constexpr uint32_t pdUp = 0x1fffffff;
constexpr unsigned slots = 32;
struct Frame {
    uint32_t epoch, pd, size;
    uint8_t bytes[SM8750_CONTRACT_REQUEST_MAX];
};
struct Runtime {
    IOService *service;
    Sm8750AdspChannel *channel;
    IOLock *lock;
    bool registered, up, wake;
    uint32_t epoch, head, count, dropped;
    Frame inbox[slots];
};
static Runtime runtime;
static IOLock *snapshotLock;
static Sm8750UsbcObservation observation;
static uint32_t observationGeneration;
static uint32_t observationPD;
static erhaipower::UsbcWakeSlot usbcWake;
static erhaipower::UsbcWakeTracker usbcWakeTracker;
extern "C" void sm8750_usbc_observation(Sm8750UsbcObservation *out) {
    IOLock *lock = __atomic_load_n(&snapshotLock, __ATOMIC_ACQUIRE);
    *out = {};
    if (!lock) return;
    uint32_t pd;
    if (sm8750_qrtr_charger_pd(&pd) != pdUp) return;
    IOLockLock(lock);
    if (runtime.up && pd == observationPD) *out = observation;
    IOLockUnlock(lock);
}
extern "C" bool sm8750_usbc_wake_attach(void (*wake)(void *), void *ctx) {
    return usbcWake.attach(wake, ctx);
}

static uint64_t uptimeMs() {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
// Time asleep since the last call. uptimeMs() stands still meanwhile, so no deadline or time stamp moves.
static uint64_t sleptMs() {
    static uint64_t seen;
    const uint64_t awakeFor = mach_absolute_time();
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_continuous_time() - awakeFor, &ns);
    const uint64_t total = ns / 1000000, slept = total - seen;
    if (slept < 100) return 0;   // the clocks are read one after the other
    seen = total;
    return slept;
}
static void signal() {
    runtime.wake = true;
    IOLockWakeup(runtime.lock, &runtime.wake, true);
}
static struct {
    bool (*event)(void *context, const uint8_t *data, uint32_t length);
    void *context;
    bool done;
} portOwner;
extern "C" void sm8750_port_events(bool (*event)(void *context, const uint8_t *data, uint32_t length), void *context) {
    portOwner.context = context;
    __atomic_store_n(&portOwner.event, event, __ATOMIC_RELEASE);
}
extern "C" void sm8750_port_done(void) {
    __atomic_store_n(&portOwner.done, true, __ATOMIC_RELEASE);
    IOLockLock(runtime.lock);
    signal();
    IOLockUnlock(runtime.lock);
}
static void link(void *, int up) {
    IOLockLock(runtime.lock);
    if (runtime.up != bool(up)) {
        runtime.up = up;
        ++runtime.epoch;
        observation = {};
    }
    signal();
    IOLockUnlock(runtime.lock);
}
static void receive(void *, const uint8_t *bytes, uint32_t size) {
    if (!bytes || size < 12 || size > sizeof(Frame::bytes)) return;
    uint32_t owner = pbat_le32(bytes), generation;
    if ((owner != SM8750_CONTRACT_OWNER && owner != USBC_PAN_OWNER && !boardOwner(owner)) ||
        sm8750_qrtr_charger_pd(&generation) != pdUp) return;
    IOLockLock(runtime.lock);
    if (runtime.up && runtime.count < slots) {
        Frame &f = runtime.inbox[(runtime.head + runtime.count++) % slots];
        f.epoch = runtime.epoch; f.pd = generation; f.size = size;
        memcpy(f.bytes, bytes, size);
    } else ++runtime.dropped;
    signal();
    IOLockUnlock(runtime.lock);
}
static void flag(const char *key, bool value) {
    runtime.service->setProperty(key, value ? kOSBooleanTrue : kOSBooleanFalse);
}
static void number(const char *key, uint64_t value, unsigned bits = 32) {
    runtime.service->setProperty(key, value, bits);
}
}

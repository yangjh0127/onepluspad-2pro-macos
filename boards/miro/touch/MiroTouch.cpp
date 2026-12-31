// SPDX-License-Identifier: BSD-2-Clause-Patent
// Redmi K80 Pro (miro) touch: the FocalTech FT3683 on qupv3_se2 SPI (pins 40-43), IRQ 162, reset 161,
// AVDD GPIO 114, IOVDD L12B. The controller has its own flash: nothing is downloaded. Pins and protocol:
// stock dtbo focaltech_ts@0, SunUEFI-miro tools/patches/miro-touch-ft3683-spi.patch and
// uefi/components/miro-touch/MiroTouch.c. HID integration: drivers/common/touch/TouchScreen.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IONotifier.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include "../../../drivers/common/tlmm/Sm8750TlmmIrq.h"
#include "../../../drivers/common/privilege/CallerPrivilege.h"
#include <Sm8750BoardServices.h>
#include <Sm8750DisplayFollow.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "TouchBoard.h"
#include "TouchWake.h"
#include "TouchScreen.h"
#include "TouchSpi.h"
#include "Ft3683Protocol.h"

using namespace sm8750touch;

namespace {
// The controller's own reset pin (the SPI pins and IRQ come from TouchBoard.h).
constexpr unsigned kResetGpio = 161;

bool hasDirection(const Pin &pin, bool out) {
    const uint32_t ctl = pin.regs[0];
    return !(ctl & (0xfu << 2)) && bool(ctl & (1u << 9)) == out &&
           (!(ctl & (1u << 11)) || (ctl & (1u << 12)));
}
}

class MiroTouchHID : public IOService {
    OSDeclareDefaultStructors(MiroTouchHID)
    SpiBus spi{};
    Pin interrupt{};
    Pin resetPin{};
    sm8750tlmm::Pin irqPin{};
    IONotifier *sleepNotifier = nullptr;
    void *pendingSleepRef = nullptr;
    volatile uint32_t stopping = 0, running = 0;
    volatile uint32_t systemAsleep = 0;
    bool configured = false;
    TouchWakeMachine wakeState{};
    uint32_t publishedWakes = ~0u, publishedReloads = ~0u, publishedSkips = ~0u;
    bool publishedAsleep = false;
    sm8750display::Follow displayFollow{};
    static void irqThread(void *context, wait_result_t);
    static void sleepChanged(void *context, int);
    static IOReturn sleepWakeEntry(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t);
    IOWorkLoop *pollLoop = nullptr;
    IOTimerEventSource *pollTimer = nullptr;
    bool pollAdded = false;
    uint64_t edges = 0;
    uint32_t badReports = 0;
    bool contactsDown = false;
    TouchScreen screen{"MiroTouch", "FT3683 Touch Screen", "MiroTouchScreen"};

    bool shouldSleep() const {
        return displayFollow.dark() || __atomic_load_n(&systemAsleep, __ATOMIC_ACQUIRE) != 0;
    }
    bool irqHwArmed() const { return interrupt.regs && (interrupt.regs[2] & sm8750irq::tlmm::kCfgEnable) != 0; }
    void ackPendingSleep();
    bool checkControllerAlive();
    bool reloadController();
    uint32_t serviceStep();
    void waitWorker(volatile uint32_t *event, uint32_t seen, uint32_t waitMs);
    static void pollTick(OSObject *owner, IOTimerEventSource *timer);
    static bool eventServicePublished(void *target, void *, IOService *service, IONotifier *);
    static void displayPublished(void *context, IOService *display);
    void publishNativeProps();
    void processContacts(const ft3683_contact *contacts, unsigned count);
    void cancelAllTouches();
    void kickWorker() {
        if (irqPin.ok) sm8750irq::kick(&irqPin.s->gen[irqPin.slot]);
        else if (pollAdded && pollTimer && !__atomic_load_n(&stopping, __ATOMIC_ACQUIRE))
            pollTimer->setTimeoutMS(1);
    }
    bool report();
    void releaseBus();

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
};
OSDefineMetaClassAndStructors(MiroTouchHID, IOService)

void MiroTouchHID::publishNativeProps() {
    char uuid[40]{};
    bool published = false;
    if (screen.lock) {
        IOLockLock(screen.lock);
        strlcpy(uuid, screen.uuid.uuid, sizeof(uuid));
        published = screen.device != nullptr;
        IOLockUnlock(screen.lock);
    }
    setProperty("MiroTouchNativePublished", published);
    setProperty("MiroTouchNativeDriver", screen.eventDriver);
    setProperty("MiroTouchNativeDisplayUUID", uuid[0] ? uuid : "none");
    setProperty("MiroTouchNativeReports", uint64_t(screen.router.reports), 64);
    setProperty("MiroTouchNativeSent", uint64_t(__atomic_load_n(&screen.sent, __ATOMIC_RELAXED)), 64);
    setProperty("MiroTouchNativeErrors", uint64_t(__atomic_load_n(&screen.errors, __ATOMIC_RELAXED)), 64);
    setProperty("MiroTouchNativeDowns", uint64_t(screen.router.downs), 64);
    setProperty("MiroTouchNativeUps", uint64_t(screen.router.ups), 64);
    setProperty("MiroTouchNativeMaxFingers", uint64_t(screen.router.maxFingers), 64);
}

bool MiroTouchHID::eventServicePublished(void *target, void *, IOService *service, IONotifier *) {
    auto *self = static_cast<MiroTouchHID *>(target);
    if (self->screen.adopt(service)) self->publishNativeProps();
    return true;
}

void MiroTouchHID::displayPublished(void *context, IOService *display) {
    auto *self = static_cast<MiroTouchHID *>(context);
    if (!self || __atomic_load_n(&self->stopping, __ATOMIC_ACQUIRE)) return;
    if (self->screen.displayed(display)) self->kickWorker();
}

void MiroTouchHID::cancelAllTouches() {
    contactsDown = false;
    if (screen.cancel()) publishNativeProps();
}

void MiroTouchHID::processContacts(const ft3683_contact *contacts, unsigned count) {
    NativeContact nc[FT3683_MAX_CONTACTS];
    unsigned outCount = 0;
    for (unsigned i = 0; i < count && outCount < FT3683_MAX_CONTACTS; ++i)
        nc[outCount++] = NativeContact{uint8_t(contacts[i].id + 1), false, contacts[i].x, contacts[i].y};
    contactsDown = outCount != 0;
    if (screen.update(nc, outCount, sm8750touchboard::panel_width, sm8750touchboard::panel_height)) publishNativeProps();
}

bool MiroTouchHID::report() {
    uint8_t frame[FT3683_REPORT_BYTES];
    if (ft3683_read(&spi, FT3683_REG_TOUCH_DATA, frame, sizeof(frame))) {
        ++badReports;
        return true;
    }
    if (ft3683_report_ok(frame)) {
        ++badReports;
        return true;
    }
    ft3683_contact contacts[FT3683_MAX_CONTACTS];
    const unsigned count = ft3683_contacts(frame, sm8750touchboard::panel_width, sm8750touchboard::panel_height, contacts);
    processContacts(contacts, count);
    return true;
}

bool MiroTouchHID::checkControllerAlive() {
    return ft3683_chip_id(&spi) == 0;
}

bool MiroTouchHID::reloadController() {
    // Reset the panel's touch die: low 10 ms, then high and 200 ms for it to boot
    // (SunUEFI-miro tools/patches/miro-touch-ft3683-spi.patch fts_hw_init: msleep(10), msleep(200)).
    if (!resetPin.regs) return false;
    resetPin.set(false);
    IOSleep(10);
    resetPin.set(true);
    IOSleep(200);
    if (interrupt.regs) interrupt.regs[3] = 0;
    const bool ok = checkControllerAlive();
    if (ok && irqPin.ok) irqPin.clear();
    setProperty("MiroTouchRecoveryFailed", !ok);
    IOLog("MiroTouch: controller reset %s\n", ok ? "succeeded" : "failed");
    return ok;
}

void MiroTouchHID::sleepChanged(void *context, int) {
    auto *t = static_cast<MiroTouchHID *>(context);
    if (!__atomic_load_n(&t->stopping, __ATOMIC_ACQUIRE)) t->kickWorker();
}

IOReturn MiroTouchHID::sleepWakeEntry(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t) {
    auto *self = static_cast<MiroTouchHID *>(target);
    auto *note = static_cast<IOPowerStateChangeNotification *>(argument);
    if (__atomic_load_n(&self->stopping, __ATOMIC_ACQUIRE)) return kIOReturnSuccess;
    switch (type) {
    case kIOMessageSystemWillSleep:
        __atomic_store_n(&self->systemAsleep, 1u, __ATOMIC_RELEASE);
        if ((self->irqPin.ok || self->pollAdded) && self->screen.lock && note && note->powerRef) {
            IOLockLock(self->screen.lock);
            void *stale = self->pendingSleepRef;
            self->pendingSleepRef = note->powerRef;
            IOLockUnlock(self->screen.lock);
            if (stale) acknowledgeSleepWakeNotification(stale);
            note->returnValue = 5000000;
        }
        self->kickWorker();
        break;
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemHasPoweredOn:
        __atomic_store_n(&self->systemAsleep, 0u, __ATOMIC_RELEASE);
        self->kickWorker();
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}

void MiroTouchHID::ackPendingSleep() {
    if (!screen.lock) return;
    IOLockLock(screen.lock);
    void *ref = pendingSleepRef;
    pendingSleepRef = nullptr;
    IOLockUnlock(screen.lock);
    if (ref) acknowledgeSleepWakeNotification(ref);
}

uint32_t MiroTouchHID::serviceStep() {
    if (screen.sync(this)) publishNativeProps();
    struct Ops {
        MiroTouchHID *self;
        void onSleep() {
            if (self->irqPin.ok) self->irqPin.mask();
            self->cancelAllTouches();
            self->ackPendingSleep();
        }
        void syncPen() {}
        bool checkFirmwareAlive() { return self->checkControllerAlive(); }
        bool reloadFirmware() { return self->reloadController(); }
        bool irqLatched() { return self->irqPin.latched(); }
        void maskAndClearIrq() {
            self->irqPin.mask();
            self->irqPin.clear();
        }
        void armIrq() {
            if (self->irqPin.live()) self->irqPin.arm();
        }
        bool readFrame() {
            ++self->edges;
            return self->report();
        }
    } ops{this};
    const uint32_t waitMs = wakeState.step(ops, shouldSleep(), irqPin.live());
    const bool asleepNow = wakeState.asleep();
    if (asleepNow != publishedAsleep || wakeState.wakes != publishedWakes ||
        wakeState.reloads != publishedReloads || wakeState.aliveSkips != publishedSkips) {
        publishedAsleep = asleepNow;
        publishedWakes = wakeState.wakes;
        publishedReloads = wakeState.reloads;
        publishedSkips = wakeState.aliveSkips;
        setProperty("MiroTouchDisplayAsleep", asleepNow);
        setProperty("MiroTouchWakeCount", uint64_t(wakeState.wakes), 32);
        setProperty("MiroTouchWakeReloads", uint64_t(wakeState.reloads), 32);
        setProperty("MiroTouchIrqLive", irqPin.live());
        setProperty("MiroTouchIrqArmed", irqHwArmed());
    }
    return waitMs;
}

void MiroTouchHID::pollTick(OSObject *owner, IOTimerEventSource *timer) {
    auto *dev = static_cast<MiroTouchHID *>(owner);
    if (__atomic_load_n(&dev->stopping, __ATOMIC_ACQUIRE)) return;
    const uint32_t waitMs = dev->serviceStep();
    if (!__atomic_load_n(&dev->stopping, __ATOMIC_ACQUIRE) && !dev->shouldSleep()) {
        const uint32_t nextMs = dev->wakeState.forceReload ? waitMs : kDrainYieldMs;
        timer->setTimeoutMS(nextMs ? nextMs : kDrainYieldMs);
    }
}

void MiroTouchHID::waitWorker(volatile uint32_t *event, uint32_t seen, uint32_t waitMs) {
    if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) ||
        sm8750irq::generation(event) != seen ||
        screen.uuid.hasPending() ||
        (!shouldSleep() && irqHwArmed() && irqPin.latched())) return;
    irqPin.wait(seen, waitMs);
}

void MiroTouchHID::irqThread(void *context, wait_result_t) {
    auto *dev = static_cast<MiroTouchHID *>(context);
    auto *event = &dev->irqPin.s->gen[dev->irqPin.slot];
    while (!__atomic_load_n(&dev->stopping, __ATOMIC_ACQUIRE)) {
        const uint32_t seen = sm8750irq::generation(event);
        const uint32_t waitMs = dev->serviceStep();
        dev->waitWorker(event, seen, waitMs);
    }
    dev->irqPin.mask();
    dev->ackPendingSleep();
    __atomic_store_n(&dev->running, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

void MiroTouchHID::releaseBus() {
    __atomic_store_n(&stopping, 1u, __ATOMIC_RELEASE);
    displayFollow.stop();
    if (sleepNotifier) {
        sleepNotifier->remove();
        sleepNotifier = nullptr;
    }
    if (pollAdded) {
        pollTimer->cancelTimeout();
        pollLoop->removeEventSource(pollTimer);
        pollAdded = false;
    }
    OSSafeReleaseNULL(pollTimer);
    OSSafeReleaseNULL(pollLoop);
    if (irqPin.ok) {
        sm8750irq::kick(&irqPin.s->gen[irqPin.slot]);
        while (__atomic_load_n(&running, __ATOMIC_ACQUIRE)) IOSleep(1);   // 1 ms poll, as ErhaiTouch
        irqPin.mask();
        __atomic_store_n(&irqPin.s->gpio1[irqPin.slot], 0u, __ATOMIC_RELEASE);
        __atomic_fetch_and(&irqPin.s->claimed, ~(1u << irqPin.slot), __ATOMIC_RELEASE);
        irqPin.ok = false;
    }
    ackPendingSleep();
    cancelAllTouches();
    screen.close();
    if (configured) {
        interrupt.regs[0] = interrupt.control;
        for (auto &pin : spi.pin) pin.restore();
        if (resetPin.map) resetPin.restore();
        configured = false;
    }
    OSSafeReleaseNULL(interrupt.map);
    for (auto &pin : spi.pin) OSSafeReleaseNULL(pin.map);
    OSSafeReleaseNULL(resetPin.map);
}

bool MiroTouchHID::start(IOService *provider) {
    spi.setRate(sm8750touchboard::spiMaxHz);

    char why[160]{};
    bool irqOk = false;
    bool ready = interrupt.open(sm8750touchboard::irq);
    for (unsigned i = 0; ready && i < 4; ++i) ready = spi.open(i, sm8750touchboard::miso + i);
    if (ready) {
        configured = true;
        for (unsigned i = 0; i < 4; ++i) {
            spi.pin[i].configure(i % 2 ? 1 : 2, false);
            spi.pin[i].regs[2] = spi.pin[i].intr & ~0x81u;
        }
        __builtin_arm_dsb(0xf);
        spi.pin[TOUCH_SPI_CS].set(true);
        spi.pin[TOUCH_SPI_CLK].set(false);
        spi.pin[TOUCH_SPI_MOSI].set(false);
        spi.pin[TOUCH_SPI_CS].configure(1, true);
        spi.pin[TOUCH_SPI_CLK].configure(2, true);
        spi.pin[TOUCH_SPI_MOSI].configure(1, true);
        interrupt.configure(3, false);
        if (resetPin.open(kResetGpio)) {
            resetPin.set(true);
            resetPin.configure(1, true);
        }
        __builtin_arm_dsb(0xf);
        irqOk = irqPin.open("MiroTouch", sm8750touchboard::irq, reinterpret_cast<uintptr_t>(interrupt.regs),
                            sm8750irq::tlmm::Trigger::falling, why, sizeof why, false);
        ready = hasDirection(interrupt, false);
        for (unsigned i = 0; i < 4; ++i) ready &= hasDirection(spi.pin[i], i != 0);
        if (!ready) IOLog("MiroTouch: GPIO mux/direction readback failed\n");
    }
    if (ready) {
        // The panel's touch die may already be running (the boot loader started it): reset it and wait for the chip id.
        // Timings: SunUEFI-miro fts_hw_init (msleep(10) low, msleep(200) high).
        resetPin.set(false);
        IOSleep(10);
        resetPin.set(true);
        IOSleep(200);
        ready = ft3683_chip_id(&spi) == 0;
        if (!ready) IOLog("MiroTouch: FT3683 chip id did not read\n");
    }
    if (!ready) { releaseBus(); IOLog("MiroTouch: controller startup failed\n"); return false; }
    interrupt.regs[3] = 0;
    nativeReset(screen.router);
    setProperty("Built-In", true);
    if (!IOService::start(provider)) { releaseBus(); return false; }
    if (!screen.open(eventServicePublished, this)) { releaseBus(); IOService::stop(provider); return false; }
    const bool watchingDisplay = displayFollow.start(&MiroTouchHID::sleepChanged, this, &MiroTouchHID::displayPublished);
    if (!watchingDisplay) IOLog("MiroTouch: failed to watch NativeGopDisplay\n");
    setName(SM8750_TOUCH_SERVICE);
    if (screen.sync(this)) publishNativeProps();
    if (!screen.device) {
        publishNativeProps();
        if (watchingDisplay) IOLog("MiroTouch: waiting for NativeGopDisplay IOMFBUUID before publishing native touch screen\n");
    }
    sleepNotifier = registerSleepWakeInterest(&MiroTouchHID::sleepWakeEntry, this);
    if (!irqOk) {
        IOLog("MiroTouch: IRQ setup failed: %s; falling back to 2 ms polling\n", why);
        pollLoop = IOWorkLoop::workLoop();
        pollTimer = IOTimerEventSource::timerEventSource(this, pollTick);
        pollAdded = pollLoop && pollTimer && pollLoop->addEventSource(pollTimer) == kIOReturnSuccess;
        if (!pollAdded) {
            IOLog("MiroTouch: polling worker setup failed\n");
            releaseBus(); IOService::stop(provider); return false;
        }
        pollTimer->setTimeoutMS(kDrainYieldMs);
        registerService();
        return true;
    }
    thread_t worker = nullptr;
    running = 1;
    if (kernel_thread_start(irqThread, this, &worker) != KERN_SUCCESS) {
        running = 0;
        releaseBus(); IOService::stop(provider); return false;
    }
    thread_deallocate(worker);
    registerService();
    return true;
}

void MiroTouchHID::stop(IOService *provider) {
    releaseBus();
    IOService::stop(provider);
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
// Miro: one PMIC GLINK channel for the gauge's charger, UCSI and alternate modes.
#include "PowerSource.h"
#include "ErhaiPowerBoard.h"
#include "Sm8750AdspContract.h"
#include "UsbcObservation.h"
#include "UsbcPan.h"
#include "UsbcWake.h"
#include <Sm8750PowerContract.h>
#include "ErhaiGauge.h"
#include "ErhaiPowerHid.h"
#include "Sm8750TlmmPins.h"
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include "Mca.h"
namespace erhaipower {
static constexpr bool boardOwner(uint32_t owner) { return owner == PBM_OWNER; }
}
#include "PmicTransport.h"

namespace erhaipower {
static uint64_t relinkAt, relinkMs; // UCSI quarantine recovery
static bool gaugeReady;
static sm8750tlmm::I2cBus gaugeBus;

struct Session {
    uint32_t epoch, pd;
    bool ready;
    Sm8750ChargeContract contract;
    UsbcPan port;
    Mca mca;
    uint64_t contractRefresh, nextGauge, nextSlow;
};
static Session session;
static PbmState battery;

static void reset(uint32_t epoch, uint32_t pd, bool ready) {
    session.epoch = epoch;
    session.pd = pd;
    session.ready = ready;
    session.mca.reset();
    session.port = UsbcPan{};
    session.port.enable = ready;
    session.contractRefresh = relinkAt = relinkMs = 0;
    sm8750_contract_link(&session.contract, ready);
    session.contract.connector = ERHAI_UCSI_CONNECTOR;
    ++observationGeneration;
    __atomic_store_n(&portOwner.done, false, __ATOMIC_RELEASE);
    flag("ChargerServiceReady", ready);
    flag("McaValid", false);
    flag("TelemetryValid", false);
    invalidate();
}

static void dispatch(const Frame &f, uint64_t now) {
    if (f.epoch != session.epoch || f.pd != session.pd || !session.ready) return;
    Sm8750ChargeContract &c = session.contract;
    if (pbat_le32(f.bytes) == USBC_PAN_OWNER) {
        if (session.port.receive(f.bytes, f.size)) {
            sm8750_contract_refresh(&c);
            const auto event = __atomic_load_n(&portOwner.event, __ATOMIC_ACQUIRE);
            if (!event || !event(portOwner.context, f.bytes, f.size)) session.port.acknowledge(f.bytes[12]);
        }
        return;
    }

    if (sm8750_contract_u32(f.bytes) == SM8750_CONTRACT_OWNER) {
        const bool wasSink = c.status_valid && c.connected && c.sink;
        if (sm8750_contract_receive(&c, now, f.bytes, f.size) == 2 && wasSink != (c.connected && c.sink))
            session.mca.reset();
    } else {
        session.mca.receive(f.bytes, f.size, now);
    }
}

static void pump(uint64_t now) {
    Session &s = session;
    Sm8750ChargeContract &c = s.contract;
    uint8_t bytes[SM8750_CONTRACT_REQUEST_MAX];
    if (__atomic_exchange_n(&portOwner.done, false, __ATOMIC_ACQ_REL)) s.port.acknowledge(0);
    if (s.port.next(now, bytes) && sm8750_adsp_send(runtime.channel, bytes, UsbcPan::kRequestBytes)) s.port.unsent();
    if (now >= s.contractRefresh) {
        sm8750_contract_refresh(&c); s.contractRefresh = now + 5000;
    }
    /* One UCSI transport timeout quarantines the contract until the link is
     * rebuilt. Rebuild it 30 s later, then at doubling intervals up to 8 min
     * while it keeps failing. */
    if (c.quarantined) {
        if (!relinkAt) {
            relinkMs = relinkMs ? (relinkMs * 2 < 480000 ? relinkMs * 2 : 480000) : 30000;
            relinkAt = now + relinkMs;
        }
        if (now >= relinkAt) {
            sm8750_contract_link(&c, true);
            c.connector = ERHAI_UCSI_CONNECTOR;
            relinkAt = 0;
        }
    } else if (sm8750_contract_status_fresh(&c, now)) relinkMs = 0;

    unsigned n = sm8750_contract_next(&c, now, bytes);
    if (n && sm8750_adsp_send(runtime.channel, bytes, n)) sm8750_contract_timeout(&c, now);
    if (s.mca.next(now, bytes) && sm8750_adsp_send(runtime.channel, bytes, Mca::requestBytes))
        s.mca.finish(now, false);
}

static bool sessionCurrent() {
    uint32_t generation = 0;
    bool ready = sm8750_qrtr_charger_pd(&generation) == pdUp;
    IOLockLock(runtime.lock);
    const bool same = runtime.epoch == session.epoch && generation == session.pd &&
                      (ready && runtime.up) == session.ready;
    IOLockUnlock(runtime.lock);
    return same;
}

static void sample(uint64_t now) {
    if (now < session.nextGauge) return;
    session.nextGauge = now + kGaugeSweepMs;
    PbmState &b = battery;
    b.slow_due = now >= session.nextSlow;
    if (b.slow_due) session.nextSlow = now + 60000;
    gaugeSweep(gaugeReady ? &gaugeBus : nullptr, ERHAI_GAUGE_ADDRESS, b, [](int) {});
    const auto &c = session.contract;
    const Mca &m = session.mca;
    const bool known = sm8750_contract_status_fresh(&c, now);
    const bool disconnected = known && (!c.connected || !c.sink);
    const bool online = m.online() && !disconnected;
    // A fresh gauge response establishes pack presence independently of MCA.
    const bool present = pagani_bm_has(&b, PbmVoltage) && b.value[PbmVoltage] > 0;
    if (!sessionCurrent()) return;
    const auto put = [&](int field, int32_t value) {
        b.value[field] = value;
        b.valid |= pagani_bm_bit(field);
    };
    put(PbmPresent, present);
    put(PbmUsbOnline, online);
    put(PbmUsbVoltage, online ? m.uv : 0);
    put(PbmUsbCurrent, online ? m.ua : 0);
    put(PbmStatus, Mca::status(online, b.value[PbmCapacity], b.value[PbmCurrent]));
    bool ok = present && publish(runtime.service, b, c, ChargeView{}, now);
    if (!ok) invalidate();
    flag("TelemetryValid", ok);
    flag("McaValid", m.valid);
    number("McaRealType", m.valid ? m.type : 0);
    number("BatteryGaugeErrors", gaugeBus.errors);
    if (ok) {
        number("BatteryGaugePercent", b.value[PbmCapacity] / 100);
        number("PackTemperatureCentiC", b.value[PbmTemperature]);
        number("PackVoltageUV", b.value[PbmVoltage]);
        number("NetChargeCurrentUA", -int64_t(b.value[PbmCurrent]), 64);
    }
}

static void publishPresence() {
    static UsbcPort *port;
    if (!port) {
        const UsbcPort unknown = {};
        OSData *d = OSData::withBytes(&unknown, sizeof unknown);
        if (!d) return;
        port = static_cast<UsbcPort *>(const_cast<void *>(d->getBytesNoCopy()));
        IOService::publishResource(UsbcPresence::kResource, d);
        d->release();
    }
    const Sm8750ChargeContract &c = session.contract;
    port->publish(UsbcPresence::next(port->read(), c.status_valid, c.connected, c.status_raw[3] >> 5));
}

static void worker(void *, wait_result_t) {
    IOLockLock(runtime.lock);
    while (!runtime.registered) IOLockSleep(runtime.lock, &runtime.registered, THREAD_UNINT);
    bool registered = runtime.channel != nullptr;
    IOLockUnlock(runtime.lock);
    if (!registered) {
        // No callbacks are registered. The preparatory worker is the last lock user.
        IOLockFree(runtime.lock);
        bzero(&runtime, sizeof(runtime));
        return;
    }
    for (;;) {
        Frame packet;
        IOLockLock(runtime.lock);
        bool up = runtime.up;
        uint32_t epoch = runtime.epoch, dropped = runtime.dropped;
        IOLockUnlock(runtime.lock);
        uint32_t pd = 0;
        bool ready = sm8750_qrtr_charger_pd(&pd) == pdUp && up;
        if (session.epoch != epoch || session.pd != pd || session.ready != ready) {
            reset(epoch, pd, ready); flag("PMICChannelUp", up);
        }
        // Drain every queued reply before running deadline/refresh logic so an answer
        // received during or right after s2idle is never spuriously timed out.
        for (;;) {
            IOLockLock(runtime.lock);
            if (!runtime.count || runtime.epoch != epoch || runtime.up != up) {
                IOLockUnlock(runtime.lock);
                break;
            }
            packet = runtime.inbox[runtime.head];
            runtime.head = (runtime.head + 1) % slots;
            --runtime.count;
            IOLockUnlock(runtime.lock);
            if (ready) dispatch(packet, uptimeMs());
        }
        uint64_t now = uptimeMs();
        if (!sessionCurrent()) continue;
        if (ready) pump(now);
        sample(now);
        if (!sessionCurrent()) continue;
        publishPresence();
        IOLockLock(runtime.lock);
        bool notifyUsbc = false;
        if (runtime.epoch == session.epoch) {
            observation = sm8750_usbc_observe(&session.contract, true, ready, now);
            observation.generation = observationGeneration;
            observationPD = session.pd;
            erhaipower::UsbcWakeKey key = {
                observation.ready != 0,
                observation.valid != 0,
                session.pd,
                observation.generation,
                observation.ucsi_version,
                observation.connector,
                observation.status_bytes,
                {},
            };
            for (unsigned i = 0; i < 16; ++i) key.status[i] = observation.status[i];
            notifyUsbc = usbcWakeTracker.observe(key);
        }
        if (notifyUsbc) {
            IOLockUnlock(runtime.lock);
            usbcWake.notify();
            IOLockLock(runtime.lock);
        }
        if (!runtime.count && !runtime.wake) {
            uint64_t deadline;
            const unsigned delay = session.contract.stage != Sm8750ContractIdle || session.mca.deadline ? 100 : 500;
            clock_interval_to_deadline(delay, kMillisecondScale, &deadline);
            IOLockSleepDeadline(runtime.lock, &runtime.wake, deadline, THREAD_UNINT);
            if (sleptMs()) {
                session.mca.reset();
                session.nextGauge = session.contractRefresh = 0;
                sm8750_contract_invalidate(&session.contract, SM8750_CONTRACT_CHANGED, 1);
                ++observationGeneration;
                runtime.wake = false;
                IOLockUnlock(runtime.lock);
                wake();
                continue;
            }
        }
        runtime.wake = false;
        IOLockUnlock(runtime.lock);
        if (dropped) number("DroppedMessages", dropped);
    }
}

static void gaugeStart() {
    const uint32_t address = ERHAI_GAUGE_ADDRESS;
    static const unsigned pins[2] = ERHAI_GAUGE_PINS;
    gaugeReady = gaugeBus.map(ERHAI_GAUGE_TLMM, pins);
    if (gaugeReady) gaugeBus.take(sm8750tlmm::i2cTiming(sm8750i2c::kStandardModeNs, kGaugeStretchNs));
    else IOLog("ErhaiPower: battery gauge at %#x: the I2C pins do not map; the battery stays unknown\n", address);
    number("BatteryGaugeAddress", address);
}
static bool start(IOService *service) {
    if (runtime.service) return false;
    runtime.lock = IOLockAlloc();
    if (!runtime.lock) return false;
    runtime.service = service;
    pagani_bm_init(&battery);
    gaugeStart();
    flag("ChargerServiceReady", false); flag("TelemetryValid", false); flag("PMICChannelUp", false);
    thread_t th;
    if (kernel_thread_start(worker, nullptr, &th) != KERN_SUCCESS) {
        IOLockFree(runtime.lock); bzero(&runtime, sizeof(runtime)); return false;
    }
    thread_deallocate(th);
    static const Sm8750AdspClient client = {link, receive};
    Sm8750AdspChannel *ch = sm8750_adsp_channel(ERHAI_PMIC_CHANNEL, 1024, 8, 0, &client, nullptr);
    if (ch) service->retain();
    IOLockLock(runtime.lock);
    runtime.channel = ch; runtime.registered = true;
    IOLockWakeup(runtime.lock, &runtime.registered, true);
    IOLockUnlock(runtime.lock);
    if (!ch) return false;
    __atomic_store_n(&snapshotLock, runtime.lock, __ATOMIC_RELEASE);
    usbcWake.notify();
    service->registerService();
    return true;
}
}

class ErhaiPower : public IOService {
    OSDeclareDefaultStructors(ErhaiPower)
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider) || !erhaipower::start(this)) return false;
        sm8750_hid::publish<ErhaiPowerHidService>(this, erhaipower::kBatteryHidSensors);
        return true;
    }
};
OSDefineMetaClassAndStructors(ErhaiPower, IOService)

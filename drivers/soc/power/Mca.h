// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi MCA, PMIC_RTR_ADSP_APPS. Layout and units: miro_mca.c, miro_mca_xfer_u32
// and miro_mca_callback. This client observes the firmware's buck charger.
#pragma once
#include "BatteryBattmgr.h"
#include "ChargeContract.h"

namespace erhaipower {
struct Mca {
    enum : uint32_t { Voltage = 0x20002, Current = 0x20004, Type = 0x2000c };
    static constexpr unsigned requestBytes = 20 + 256, responseBytes = 24 + 256;
    uint32_t property = 0, serial = 0;
    uint32_t uv = 0, ua = 0, type = 0;
    uint32_t busUv = 0, busUa = 0;
    uint64_t due = 0, deadline = 0;
    bool valid = false;

    // Linux power_supply status, with the gauge current converted to discharge-positive uA.
    static int status(bool plugged, int capacity, int current) {
        if (!plugged) return 2;             // discharging
        if (capacity >= 10000) return 4;    // full
        return current < 0 ? 1 : 3;         // charging or idle
    }
    static constexpr unsigned minBusUv = 4000000;
    bool online() const { return valid && uv >= minBusUv; }

    void reset() {
        property = uv = ua = type = busUv = busUa = 0;
        due = deadline = 0;
        valid = false;  // serial is per channel owner, including across charger restarts
    }
    void finish(uint64_t now, bool ok) {
        if (ok) {
            uv = busUv;
            ua = busUa;
        }
        valid = ok;
        property = 0;
        deadline = 0;
        due = now + 3000;  // miro_mca_poll
    }
    bool next(uint64_t now, uint8_t *out) {
        if (deadline && now >= deadline) finish(now, false);
        if (deadline || now < due) return false;
        if (!property) property = Voltage;
        for (unsigned i = 0; i < requestBytes; ++i) out[i] = 0;
        sm8750_contract_put32(out, PBM_OWNER);
        sm8750_contract_put32(out + 4, 1);
        sm8750_contract_put32(out + 8, 1);   // MCA read
        sm8750_contract_put32(out + 12, property);
        sm8750_contract_put32(out + 16, ++serial);
        deadline = now + 1000;
        return true;
    }
    void receive(const uint8_t *p, unsigned n, uint64_t now) {
        if (!deadline || n != responseBytes || sm8750_contract_u32(p) != PBM_OWNER ||
            sm8750_contract_u32(p + 4) != 1 || sm8750_contract_u32(p + 8) != 1 ||
            sm8750_contract_u32(p + 12) != property || sm8750_contract_u32(p + 20) != serial) return;
        const uint32_t value = sm8750_contract_u32(p + 24);
        deadline = 0;
        if (sm8750_contract_u32(p + 16) || value > 0x7fffffffu) {
            finish(now, false);
            return;
        }
        if (property == Voltage) {
            busUv = value;
            busUa = 0;
            if (busUv >= minBusUv) { property = Current; return; }
        } else if (property == Current) {
            busUa = value;
            property = Type;
            return;
        } else type = value;
        if (busUv < minBusUv) type = 0;
        finish(now, true);
    }
};
}  // namespace erhaipower

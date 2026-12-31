// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <initializer_list>
#include <cstring>
#include "Mca.h"
#include "ErhaiGauge.h"
#include "PowerSourceMap.h"

using namespace erhaipower;

int main()
{
    Mca client;
    uint8_t request[Mca::requestBytes], reply[Mca::responseBytes] = {};
    auto put = [&](int offset, uint32_t value) { sm8750_contract_put32(reply + offset, value); };
    auto ask = [&](unsigned now, uint32_t property) {
        assert(client.next(now, request));
        assert(sizeof request == 276 && sizeof reply == 280);
        assert(sm8750_contract_u32(request) == PBM_OWNER && sm8750_contract_u32(request + 4) == 1);
        assert(sm8750_contract_u32(request + 8) == 1 && sm8750_contract_u32(request + 12) == property);
        for (unsigned i = 20; i < sizeof request; ++i) assert(!request[i]);
        memcpy(reply, request, 16);
        put(16, 0);
        put(20, sm8750_contract_u32(request + 16));
    };
    auto answer = [&](unsigned now, uint32_t value) {
        put(24, value);
        client.receive(reply, sizeof reply, now);
    };
    ask(0, 0x20002);
    assert(!client.next(1, request));
    client.receive(reply, sizeof reply - 1, 2);
    for (unsigned offset : {0u, 4u, 8u, 12u, 20u}) {
        reply[offset] ^= 1;
        answer(3, 5000000);
        reply[offset] ^= 1;
        assert(client.deadline && !client.valid);
    }
    answer(4, 5000000);
    assert(!client.valid);
    ask(5, 0x20004);
    answer(6, 460000);
    ask(7, 0x2000c);
    answer(8, 10);
    assert(client.online() && client.uv == 5000000 && client.ua == 460000 && client.type == 10);
    ask(3008, 0x20002);
    answer(3009, 0);
    assert(client.valid && !client.online() && !client.ua && !client.type);
    ask(6009, 0x20002);
    unsigned serial = client.serial;
    client.reset();
    ask(6010, 0x20002);
    put(20, serial);
    answer(6011, 5000000);
    assert(!client.valid && client.deadline);
    assert(!client.next(7010, request) && !client.valid);
    ask(10010, 0x20002);
    put(16, 1);
    answer(10011, 5000000);
    assert(!client.valid && !client.deadline);

    PbmState b = {};
    Sm8750ChargeContract c = {};
    auto word = [&](int field, uint16_t raw) {
        uint8_t data[] = {uint8_t(raw), uint8_t(raw >> 8)};
        assert(gaugeStore(b, field, true, data));
    };
    word(PbmCapacity, 50);
    word(PbmChargeCounter, 3000);
    word(PbmDesign, 6000);
    word(PbmFull, 6000);
    word(PbmVoltage, 3900);
    word(PbmTemperature, 2981);
    b.value[PbmUsbOnline] = 1;
    for (int current : {-300, 0, 300}) {
        word(PbmCurrent, uint16_t(current));
        b.value[PbmStatus] = Mca::status(true, b.value[PbmCapacity], b.value[PbmCurrent]);
        auto pack = mapPower(b, c, ChargeView{}, 0);
        assert(pack.valid && pack.charging == (current > 0) && pack.amperageMa == current);
    }
    word(PbmCapacity, 100);
    assert(Mca::status(true, b.value[PbmCapacity], b.value[PbmCurrent]) == 4);
    assert(Mca::status(false, b.value[PbmCapacity], b.value[PbmCurrent]) == 2);
    uint8_t missing[2] = {};
    assert(!gaugeStore(b, PbmVoltage, false, missing));
    assert(!pagani_bm_has(&b, PbmVoltage));
}

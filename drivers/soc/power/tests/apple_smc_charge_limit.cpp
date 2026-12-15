// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../AppleSMCChargeLimit.h"
#include <assert.h>
#include <initializer_list>

using namespace erhaipower::apple_smc;

int main() {
    // Fixture offsets and selectors come from the native powerd call, independently of the decoder.
    uint8_t request[80] = {0x53, 0x4c, 0x48, 0x43};
    request[42] = 9;
    assert(decode(request, sizeof(request)).action == Action::KeyInfo);
    assert(decode(request, sizeof(request) - 1).action == Action::Unsupported);
    assert(decode(nullptr, sizeof(request)).action == Action::Unsupported);

    request[42] = 6;
    request[28] = 2;
    for (unsigned soc : {0u, 80u, 85u, 100u}) {
        request[48] = static_cast<uint8_t>(soc);
        const Request decoded = decode(request, sizeof(request));
        assert(decoded.action == Action::WriteLimit && decoded.limit == soc);
    }
    request[48] = 101;
    assert(decode(request, sizeof(request)).action == Action::Unsupported);
    request[48] = 79;
    assert(decode(request, sizeof(request)).action == Action::Unsupported);
    request[48] = 85;
    request[49] = 1;
    assert(decode(request, sizeof(request)).action == Action::Unsupported);
    request[49] = 0;
    request[29] = 1;
    assert(decode(request, sizeof(request)).action == Action::Unsupported);
    request[29] = 0;
    request[0] = 'A';
    assert(decode(request, sizeof(request)).action == Action::Unsupported);
    request[0] = 'S';
    request[42] = 5;
    assert(decode(request, sizeof(request)).action == Action::Unsupported);
}

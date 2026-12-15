// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace erhaipower::apple_smc {
constexpr size_t packetSize = 80;
constexpr size_t keyInfo = 28;
constexpr size_t command = 42;
constexpr size_t data = 48;
constexpr uint8_t writeKey = 6;
constexpr uint8_t getKeyInfo = 9;

enum class Action { Unsupported, KeyInfo, WriteLimit };
struct Request {
    Action action;
    unsigned limit;
};

// Layout from the macOS 27.3 arm64e powerd CHLS call: an 80-byte structure,
// a two-byte write payload (SOC, policy flags), and separate key-info query.
inline Request decode(const uint8_t *input, size_t length) {
    if (!input || length != packetSize ||
        input[0] != 'S' || input[1] != 'L' || input[2] != 'H' || input[3] != 'C')
        return {Action::Unsupported, 0};
    if (input[command] == getKeyInfo) return {Action::KeyInfo, 0};
    const unsigned soc = input[data];
    if (input[command] != writeKey ||
        input[keyInfo] != 2 || input[keyInfo + 1] || input[keyInfo + 2] || input[keyInfo + 3] ||
        input[data + 1] || (soc != 0 && (soc < 80 || soc > 100)))
        return {Action::Unsupported, 0};
    return {Action::WriteLimit, soc};
}
}

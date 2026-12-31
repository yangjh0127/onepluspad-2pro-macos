/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* FocalTech FT3683 SPI touch controller (Redmi K80 Pro, miro): identification and touch reports.
 * Header only, C and C++, no C library; TouchSpiTiming.h says what the including file provides.
 * Register sequence and report formats: FocalTech FT3683 SPI driver (PhorusYu/SunUEFI-miro
 * tools/patches/miro-touch-ft3683-spi.patch, verified on the K80 Pro) and the UEFI driver
 * uefi/components/miro-touch/MiroTouch.c. The chip has its own flash: nothing is downloaded. */
#ifndef SM8750_FT3683_PROTOCOL_H
#define SM8750_FT3683_PROTOCOL_H
#include "TouchSpiTiming.h"

#define FT3683_HDR_LEN      7u
#define FT3683_CRC_LEN      2u
#define FT3683_REPORT_BYTES 84u          /* 4-byte header + ten 8-byte V2 records */
#define FT3683_MAX_CONTACTS 10u

#define FT3683_REG_TOUCH_DATA 0x01u
#define FT3683_REG_INT_ACK    0x9Eu
#define FT3683_REG_CHIP_ID_L  0x9Fu
#define FT3683_REG_CHIP_ID_H  0xA3u
#define FT3683_REG_POWER_MODE 0xA5u
#define FT3683_CHIP_ID_H      0x36u
#define FT3683_CHIP_ID_L      0x83u

struct ft3683_contact {
    uint8_t id;
    int32_t x, y;
};

static inline uint16_t ft3683_crc16(const uint8_t *data, unsigned len)
{
    uint16_t crc = 0xFFFF;
    for (unsigned i = 0; i < len; ++i) {
        crc ^= data[i];
        for (unsigned b = 0; b < 8; ++b)
            crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0x8408u) : (uint16_t)(crc >> 1);
    }
    return crc;
}

/* One transfer: the 7-byte header (address, 0xA0, length high, length low, 0, 0, 0), len data bytes, then the CRC.
 * Header byte 3 answers the controller's status: bits 7 and 5 set is an error. */
static inline int ft3683_read(struct touch_spi *spi, uint8_t addr, uint8_t *out, unsigned len)
{
    const uint8_t hdr[FT3683_HDR_LEN] = {addr, 0xA0u, (uint8_t)(len >> 8), (uint8_t)(len & 0xFFu), 0, 0, 0};
    uint8_t status = 0;
    touch_spi_begin(spi);
    for (unsigned i = 0; i < FT3683_HDR_LEN; ++i) {
        const uint8_t rx = touch_spi_exchange_byte(spi, hdr[i], 0);
        if (i == 3) status = rx;
    }
    touch_spi_set(spi, TOUCH_SPI_MOSI, 0);
    touch_spi_pace(spi);
    for (unsigned i = 0; i < len; ++i) out[i] = touch_spi_read_byte(spi);
    const uint8_t lo = touch_spi_read_byte(spi), hi = touch_spi_read_byte(spi);
    touch_spi_end(spi);
    if (status & 0xA0u) return -1;
    return ft3683_crc16(out, len) == (uint16_t)(lo | (uint16_t)hi << 8) ? 0 : -2;
}

/* The 7-byte header (address, 0, 0, 1, 0, 0, 0) then the value; header byte 3 is the status. */
static inline int ft3683_write_reg(struct touch_spi *spi, uint8_t addr, uint8_t value)
{
    const uint8_t hdr[FT3683_HDR_LEN] = {addr, 0, 0, 0x01u, 0, 0, 0};
    uint8_t status = 0;
    touch_spi_begin(spi);
    for (unsigned i = 0; i < FT3683_HDR_LEN; ++i) {
        const uint8_t rx = touch_spi_exchange_byte(spi, hdr[i], 0);
        if (i == 3) status = rx;
    }
    touch_spi_exchange_byte(spi, value, 0);
    touch_spi_end(spi);
    return status & 0xA0u ? -1 : 0;
}

/* 0 when the controller answers its own id (0x36 0x83). */
static inline int ft3683_chip_id(struct touch_spi *spi)
{
    uint8_t hi = 0, lo = 0;
    if (ft3683_read(spi, FT3683_REG_CHIP_ID_H, &hi, 1)) return -1;
    if (ft3683_read(spi, FT3683_REG_CHIP_ID_L, &lo, 1)) return -2;
    return hi == FT3683_CHIP_ID_H && lo == FT3683_CHIP_ID_L ? 0 : -3;
}

/* A report the controller sent: 0 once the header is a known report mode with at most ten points. */
static inline int ft3683_report_ok(const uint8_t *buf)
{
    const unsigned mode = buf[1] >> 4, points = buf[1] & 0x0Fu;
    return (mode == 0 || mode == 2) && points <= FT3683_MAX_CONTACTS ? 0 : -1;
}

/* The contacts of a report in the panel's own axes. V2 counts its records; V1 scans legacy records until the invalid
 * point id that ends them. Returns how many; a record whose event is not down/contact is skipped. */
static inline unsigned ft3683_contacts(const uint8_t *buf, int32_t maxX, int32_t maxY,
                                       struct ft3683_contact out[FT3683_MAX_CONTACTS])
{
    const unsigned mode = buf[1] >> 4, points = buf[1] & 0x0Fu;
    const unsigned records = mode == 2 ? points : FT3683_MAX_CONTACTS;
    unsigned count = 0, seen = 0;
    for (unsigned i = 0; i < records && i < FT3683_MAX_CONTACTS; ++i) {
        const unsigned off = mode == 2 ? 4 + 8 * i : 2 + 6 * i;
        if (mode == 0 && (buf[off + 2] >> 4) >= FT3683_MAX_CONTACTS) break;
        if (off + 5 >= FT3683_REPORT_BYTES) break;
        int32_t x, y;
        if (mode == 2) {
            x = (int32_t)((((uint32_t)(buf[off] & 0x0Fu) << 12) | ((uint32_t)buf[off + 1] << 4) |
                           (buf[off + 4] >> 4)) >> 4);
            y = (int32_t)((((uint32_t)(buf[off + 2] & 0x0Fu) << 12) | ((uint32_t)buf[off + 3] << 4) |
                           (buf[off + 4] & 0x0Fu)) >> 4);
        } else {
            x = (int32_t)((((uint32_t)(buf[off] & 0x0Fu) << 11) | ((uint32_t)buf[off + 1] << 3) |
                           ((buf[off + 4] >> 5) & 0x07u)) / 10u);
            y = (int32_t)((((uint32_t)(buf[off + 2] & 0x0Fu) << 11) | ((uint32_t)buf[off + 3] << 3) |
                           ((buf[off + 4] >> 2) & 0x07u)) / 10u);
        }
        const unsigned event = buf[off] >> 6, id = buf[off + 2] >> 4;
        if (id >= FT3683_MAX_CONTACTS || (event != 0 && event != 2)) continue;
        if (x < 0 || y < 0 || x >= maxX || y >= maxY) continue;
        if (seen & (1u << id)) continue;
        seen |= 1u << id;
        out[count].id = (uint8_t)id;
        out[count].x = x;
        out[count].y = y;
        ++count;
    }
    return count;
}

#endif

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The FT3683 protocol against a model of the controller that sees only the pins. Built as C. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "TouchSpiTiming.h"
#include "Ft3683Protocol.h"

/* The pin model: bytes clocked while the chip select is low are an FTS transfer. The chip answers the header
 * bytes, then the data the header names and its CRC. */
struct touch_spi {
    volatile uint32_t *regs[4];
    uint64_t half_cycle_ticks;
    int level[4];
    int paced;
    int select_out, select_held;
    uint8_t tx[256];
    unsigned txBytes, bits, shift;
    uint8_t resp[256];
    uint8_t reg[256];
    uint8_t report[FT3683_REPORT_BYTES];
    uint8_t status;
    uint8_t crcError;
    int wrote;
    uint8_t wroteAddr, wroteValue;
};

static inline void touch_spi_set(struct touch_spi *s, enum touch_spi_pin pin, int high)
{
    if (pin == TOUCH_SPI_CS) {
        if (high) {
            assert(s->paced == 2);
        }
        s->txBytes = s->bits = 0;
        s->select_out = s->select_held = 0;
        memset(s->resp, 0, sizeof s->resp);
        s->resp[3] = s->status;
    }
    if (pin == TOUCH_SPI_CLK) {
        assert(high != s->level[pin] && s->paced && !s->level[TOUCH_SPI_CS]);
        if (high) {
            const unsigned bit = s->txBytes * 8 + s->bits;
            s->level[TOUCH_SPI_MISO] = (s->resp[bit / 8] >> (7 - bit % 8)) & 1;
            s->shift = (s->shift << 1 & 0xfeu) | (unsigned)s->level[TOUCH_SPI_MOSI];
            if (++s->bits == 8) {
                s->tx[s->txBytes++] = (uint8_t)s->shift;
                s->bits = 0;
                s->shift = 0;
                if (s->txBytes == 4) {
                    /* header known: address, 0xA0 for a read, length; build the data and its CRC */
                    const uint8_t addr = s->tx[0];
                    const unsigned len = ((unsigned)s->tx[2] << 8) | s->tx[3];
                    if (s->tx[1] == 0xA0u && len <= FT3683_REPORT_BYTES && addr == FT3683_REG_TOUCH_DATA) {
                        const uint16_t crc = ft3683_crc16(s->report, len);
                        memcpy(s->resp + FT3683_HDR_LEN, s->report, len);
                        s->resp[FT3683_HDR_LEN + len] = (uint8_t)(crc ^ s->crcError);
                        s->resp[FT3683_HDR_LEN + len + 1] = (uint8_t)(crc >> 8);
                    } else if (s->tx[1] == 0xA0u && len == 1) {
                        const uint16_t crc = ft3683_crc16(&s->reg[addr], 1);
                        s->resp[FT3683_HDR_LEN] = s->reg[addr];
                        s->resp[FT3683_HDR_LEN + 1] = (uint8_t)crc;
                        s->resp[FT3683_HDR_LEN + 2] = (uint8_t)(crc >> 8);
                    }
                } else if (s->txBytes == 8 && s->tx[1] == 0x00u && s->tx[3] == 0x01u) {
                    s->wrote = 1;
                    s->wroteAddr = s->tx[0];
                    s->wroteValue = s->tx[7];
                }
            }
        }
        s->paced = 0;
    }
    s->level[pin] = high;
}

static inline uint32_t touch_spi_get(struct touch_spi *s, enum touch_spi_pin pin) { return (uint32_t)s->level[pin] | 2u; }
static inline void touch_spi_barrier(struct touch_spi *s) { s->select_out = 1; }
static inline void touch_spi_pace(struct touch_spi *s) { s->paced = 2; }
static inline void touch_spi_pace_queued(struct touch_spi *s) { s->paced = 1; }
static inline void touch_spi_pace_loaded(struct touch_spi *s, uint32_t sample)
{
    assert(sample == touch_spi_get(s, TOUCH_SPI_MISO));
    s->paced = 2;
}

static inline void touch_delay_us(unsigned us) { (void)us; }
static inline void touch_sleep_ms(unsigned ms) { (void)ms; }

static struct touch_spi chip(void)
{
    struct touch_spi s;
    memset(&s, 0, sizeof s);
    s.level[TOUCH_SPI_CS] = s.select_held = 1;
    s.reg[FT3683_REG_CHIP_ID_H] = FT3683_CHIP_ID_H;
    s.reg[FT3683_REG_CHIP_ID_L] = FT3683_CHIP_ID_L;
    return s;
}

/* V2 records: x and y are 12-bit panel coordinates, id in the record's high nibble. */
static void v2_put(uint8_t *r, unsigned i, unsigned id, unsigned x, unsigned y)
{
    const unsigned off = 4 + 8 * i;
    r[off] = (uint8_t)((x >> 8) & 0x0f);
    r[off + 1] = (uint8_t)(x & 0xff);
    r[off + 2] = (uint8_t)(((y >> 8) & 0x0f) | (id << 4));
    r[off + 3] = (uint8_t)(y & 0xff);
    r[off + 4] = 0;
}

/* V1 records: tenths of a pixel in a 15-bit field; the low bits live in the fifth byte. */
static void v1_put(uint8_t *r, unsigned i, unsigned id, unsigned x, unsigned y)
{
    const unsigned off = 2 + 6 * i;
    const unsigned x10 = x * 10, y10 = y * 10;
    r[off] = (uint8_t)(((x10 >> 11) & 0x0f) | (2u << 6));       /* event 2: contact */
    r[off + 1] = (uint8_t)((x10 >> 3) & 0xff);
    r[off + 2] = (uint8_t)(((y10 >> 11) & 0x0f) | (id << 4));
    r[off + 3] = (uint8_t)((y10 >> 3) & 0xff);
    r[off + 4] = (uint8_t)(((x10 & 7) << 5) | ((y10 & 7) << 2));
}

int main(void)
{
    /* CRC-16/0x8408 over "123456789" (the check value of the FTS protocol's CRC). */
    assert(ft3683_crc16((const uint8_t *)"123456789", 9) == 0x6f91);

    struct touch_spi s = chip();
    assert(ft3683_chip_id(&s) == 0);
    s.reg[FT3683_REG_CHIP_ID_H] = 0x36;
    s.reg[FT3683_REG_CHIP_ID_L] = 0x82;
    assert(ft3683_chip_id(&s) == -3);

    s = chip();
    assert(ft3683_write_reg(&s, FT3683_REG_POWER_MODE, 0x00) == 0);
    assert(s.wrote && s.wroteAddr == FT3683_REG_POWER_MODE && s.wroteValue == 0x00);
    s.status = 0xA0;
    assert(ft3683_write_reg(&s, FT3683_REG_POWER_MODE, 0x00) == -1);
    s.status = 0;

    /* a V2 report: three contacts, one released (event 1) and one out of range */
    memset(s.report, 0, sizeof s.report);
    s.report[1] = (uint8_t)((2u << 4) | 4);
    v2_put(s.report, 0, 0, 100, 200);
    v2_put(s.report, 1, 1, 1439, 3199);
    v2_put(s.report, 2, 2, 1440, 10);            /* x out of range: dropped */
    v2_put(s.report, 3, 3, 5, 6);
    s.report[4 + 8 * 3] |= 0x40;                 /* event 1 (up): not a contact */
    uint8_t buf[FT3683_REPORT_BYTES];
    assert(ft3683_read(&s, FT3683_REG_TOUCH_DATA, buf, sizeof buf) == 0);
    assert(!memcmp(buf, s.report, sizeof buf));
    assert(ft3683_report_ok(buf) == 0);
    struct ft3683_contact c[FT3683_MAX_CONTACTS];
    assert(ft3683_contacts(buf, 1440, 3200, c) == 2);
    assert(c[0].id == 0 && c[0].x == 100 && c[0].y == 200);
    assert(c[1].id == 1 && c[1].x == 1439 && c[1].y == 3199);

    /* a V1 report: the record list ends at the invalid id */
    memset(s.report, 0, sizeof s.report);
    s.report[1] = (uint8_t)((0u << 4) | 2);
    v1_put(s.report, 0, 0, 100, 200);
    v1_put(s.report, 1, 1, 1439, 3199);
    assert(ft3683_read(&s, FT3683_REG_TOUCH_DATA, buf, sizeof buf) == 0);
    assert(ft3683_contacts(buf, 1440, 3200, c) == 2);
    assert(c[0].id == 0 && c[0].x == 100 && c[0].y == 200);
    assert(c[1].id == 1 && c[1].x == 1439 && c[1].y == 3199);

    /* an unknown report mode is refused; a bad CRC is refused by the read */
    s.report[1] = (uint8_t)((1u << 4) | 1);
    assert(ft3683_report_ok(s.report) == -1);
    s = chip();
    memset(s.report, 0, sizeof s.report);
    s.report[1] = (uint8_t)((2u << 4) | 1);
    v2_put(s.report, 0, 0, 10, 20);
    assert(ft3683_read(&s, FT3683_REG_TOUCH_DATA, buf, sizeof buf) == 0);
    s.crcError = 0x01;                            /* the CRC no longer matches */
    assert(ft3683_read(&s, FT3683_REG_TOUCH_DATA, buf, sizeof buf) == -2);

    puts("ft3683 protocol: PASS");
    return 0;
}

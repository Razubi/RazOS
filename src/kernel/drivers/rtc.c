#include "rtc.h"
#include <arch/i686/io.h>

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71

#define RTC_SECONDS 0x00
#define RTC_MINUTES 0x02
#define RTC_HOURS   0x04
#define RTC_DAY     0x07
#define RTC_MONTH   0x08
#define RTC_YEAR    0x09
#define RTC_STATUS_A 0x0A
#define RTC_STATUS_B 0x0B

static uint8_t read_cmos(uint8_t reg) {
    i686_outb(CMOS_ADDR, reg);
    return i686_inb(CMOS_DATA);
}

static int rtc_updating(void) {
    return (read_cmos(RTC_STATUS_A) & 0x80) != 0;
}

static uint8_t bcd_to_binary(uint8_t bcd) {
    return (uint8_t)((bcd & 0x0F) + ((bcd >> 4) * 10));
}

void rtc_get_time(RtcTime* time) {
    if (!time)
        return;

    // Wait for any update to finish (bounded: a stuck UIP bit must not hang),
    // then read all fields and re-read until the values are stable: the chip
    // can update mid-read otherwise.
    for (int guard = 0; rtc_updating() && guard < 1000000; guard++)
        ;
    uint8_t second, minute, hour, day, month, year;
    int guard = 0;
    do {
        second = read_cmos(RTC_SECONDS);
        minute = read_cmos(RTC_MINUTES);
        hour   = read_cmos(RTC_HOURS);
        day    = read_cmos(RTC_DAY);
        month  = read_cmos(RTC_MONTH);
        year   = read_cmos(RTC_YEAR);
    } while (second != read_cmos(RTC_SECONDS) && ++guard < 1000);

    uint8_t statusB = read_cmos(RTC_STATUS_B);

    // Status register B bit 2: 0 = BCD, 1 = binary. Bit 1: 0 = 12h, 1 = 24h.
    int bcd = !(statusB & 0x04);
    int hour12 = !(statusB & 0x02);
    int pm = hour12 && (hour & 0x80);

    if (bcd) {
        second = bcd_to_binary(second);
        minute = bcd_to_binary(minute);
        hour   = bcd_to_binary((uint8_t)(hour & 0x7F));
        day    = bcd_to_binary(day);
        month  = bcd_to_binary(month);
        year   = bcd_to_binary(year);
    } else {
        hour &= 0x7F;
    }

    if (hour12) {
        hour = (uint8_t)((hour % 12) + (pm ? 12 : 0));
    }

    time->second = second;
    time->minute = minute;
    time->hour   = hour;
    time->day    = day;
    time->month  = month;
    time->year   = (uint16_t)(2000 + year);
}

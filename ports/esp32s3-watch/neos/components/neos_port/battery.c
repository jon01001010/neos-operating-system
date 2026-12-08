/* The battery: the board's AXP2101 power chip, READ ONLY. Nothing here
 * writes a register of the chip (no voltages, charging or power-off
 * settings are touched); each read sends only the register's number
 * and reads one byte back.
 *
 * The registers and bits are from Lewis He's XPowersLib (MIT,
 * github.com/lewisxhe/XPowersLib, src/REG/AXP2101Constants.h and
 * src/XPowersAXP2101.hpp: isVbusGood, isBatteryConnect, isCharging,
 * getBatteryPercent, getBattVoltage, getChipID), checked against the
 * AXP2101 datasheet V1.4 that XPowersLib carries (licence:
 * LICENSES/xpowerslib-MIT.txt):
 *   0x34        the chip's I2C address
 *   0x03        IC type, 0x4A for an AXP2101
 *   0x00 bit 5  VBUS (USB) good;  bit 3  battery present
 *   0x01 6:5    battery current: 01 charging (10 discharging, 00 standby)
 *   0xA4        battery percent (the fuel gauge, on from power-on)
 *   0x34, 0x35  battery voltage, 14 bits, mV (its ADC channel is on
 *               from power-on; 0x30 bit 0 says so, read only)
 * The chip shares the board package's I2C bus with touch; the bus
 * driver locks it per transfer, and both are used from NEos's loop.
 * In the QEMU build there is no chip: every answer is -1. */
#include <stdio.h>
#include "esp_log.h"
#include "neos_port.h"

static const char *TAG = "port";

#if CONFIG_NEOS_WATCH_QEMU
int neos_port_battery(int which) { (void)which; return -1; }
void neos_port_battery_log(void) { ESP_LOGI(TAG, "battery: QEMU, no power chip (unknown)"); }

#else   /* the watch */
#include "driver/i2c_master.h"
#include "bsp/esp32_s3_touch_amoled_2_06.h"

#define AXP_ADDR      0x34
#define AXP_ID        0x4A
#define R_STATUS1     0x00
#define R_STATUS2     0x01
#define R_IC_TYPE     0x03
#define R_ADC_ENABLE  0x30
#define R_VBAT_H      0x34
#define R_VBAT_L      0x35
#define R_PERCENT     0xA4
#define TIMEOUT_MS    50

static i2c_master_dev_handle_t s_dev;
static int s_state;                  /* 0 not looked for, 1 found, -1 not there */
static int s_id = -1;                /* what 0x03 said, for the log */

/* the chip, looked for once (a probe sends no data: nothing written) */
static int chip(void)
{
    if (s_state) return s_state > 0;
    s_state = -1;
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus || i2c_master_probe(bus, AXP_ADDR, TIMEOUT_MS) != ESP_OK) return 0;
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = AXP_ADDR,
        .scl_speed_hz = CONFIG_BSP_I2C_CLK_SPEED_HZ,
    };
    if (i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) return 0;
    uint8_t reg = R_IC_TYPE, v = 0;
    if (i2c_master_transmit_receive(s_dev, &reg, 1, &v, 1, TIMEOUT_MS) != ESP_OK) return 0;
    s_id = v;
    if (v != AXP_ID) return 0;       /* something else at 0x34: leave it alone */
    s_state = 1;
    return 1;
}

/* one register, or -1 */
static int rd(uint8_t reg)
{
    uint8_t v = 0;
    if (!chip()) return -1;
    if (i2c_master_transmit_receive(s_dev, &reg, 1, &v, 1, TIMEOUT_MS) != ESP_OK) return -1;
    return v;
}

int neos_port_battery(int which)
{
    int s1 = rd(R_STATUS1);
    if (s1 < 0) return -1;
    switch (which) {
    case 0: {
        if (!(s1 & 0x08)) return -1;                 /* no battery */
        int p = rd(R_PERCENT);
        if (p < 0) return -1;
        return p > 100 ? 100 : p;
    }
    case 1: {
        if (!(s1 & 0x08)) return 0;
        int s2 = rd(R_STATUS2);
        if (s2 < 0) return -1;
        return ((s2 >> 5) & 3) == 1;
    }
    case 2:
        return (s1 >> 5) & 1;
    case 3: {                                        /* the voltage, mV (the log) */
        if (!(s1 & 0x08)) return -1;
        int h = rd(R_VBAT_H), l = rd(R_VBAT_L);
        if (h < 0 || l < 0) return -1;
        return ((h & 0x3F) << 8) | l;
    }
    }
    return -1;
}

void neos_port_battery_log(void)
{
    if (!chip()) {
        if (s_id >= 0) ESP_LOGW(TAG, "battery: 0x%02x answers, but its type is 0x%02x, not an AXP2101 (0x4a): not read", AXP_ADDR, s_id);
        else ESP_LOGW(TAG, "battery: no answer from 0x%02x (no power chip found)", AXP_ADDR);
        return;
    }
    int pct = neos_port_battery(0), chg = neos_port_battery(1), usb = neos_port_battery(2);
    int mv = neos_port_battery(3), adc = rd(R_ADC_ENABLE);
    const char *power = usb == 1 ? "USB power" : usb == 0 ? "no USB power" : "USB unknown";
    if (pct < 0 && mv < 0) {
        ESP_LOGI(TAG, "battery: chip found, no battery, %s", power);
        return;
    }
    char volts[40];
    if (mv > 0) snprintf(volts, sizeof volts, "%d.%02d V", mv / 1000, (mv % 1000) / 10);
    else snprintf(volts, sizeof volts, "voltage not measured%s", adc >= 0 && !(adc & 1) ? " (its ADC is off)" : "");
    ESP_LOGI(TAG, "battery: chip found, battery %s %d%%, %s, %s",
             volts, pct, chg == 1 ? "charging" : chg == 0 ? "not charging" : "charging unknown", power);
}
#endif

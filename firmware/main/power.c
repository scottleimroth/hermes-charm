#include "power.h"
#include "esp_log.h"

static const char *TAG = "pmu";
static i2c_master_dev_handle_t s_dev;

#define AXP2101_ADDR        0x34
#define REG_STATUS1         0x00   /* bit3: battery present */
#define REG_STATUS2         0x01   /* bits 6:5 = 01 charging */
#define REG_GAUGE_CTRL      0x18   /* bit3: fuel gauge enable */
#define REG_ADC_CTRL        0x30   /* bit0: battery voltage ADC */
#define REG_BAT_DET_CTRL    0x68   /* bit0: battery detection */
#define REG_BAT_PERCENT     0xA4

static esp_err_t rd(uint8_t reg, uint8_t *v)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, v, 1, 100);
}

static esp_err_t set_bit(uint8_t reg, uint8_t bit)
{
    uint8_t v;
    esp_err_t e = rd(reg, &v);
    if (e != ESP_OK) return e;
    if (v & (1u << bit)) return ESP_OK;
    uint8_t w[2] = {reg, (uint8_t)(v | (1u << bit))};
    return i2c_master_transmit(s_dev, w, 2, 100);
}

esp_err_t power_init(i2c_master_bus_handle_t bus)
{
    if (!bus) return ESP_ERR_INVALID_ARG;
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = AXP2101_ADDR,
                              .scl_speed_hz = 400000};
    esp_err_t e = i2c_master_bus_add_device(bus, &dc, &s_dev);
    if (e != ESP_OK) return e;
    /* same enables as Waveshare's 01_AXP2101 example (XPowersLib): detection, VBAT ADC, gauge */
    set_bit(REG_BAT_DET_CTRL, 0);
    set_bit(REG_ADC_CTRL, 0);
    e = set_bit(REG_GAUGE_CTRL, 3);
    if (e != ESP_OK) ESP_LOGW(TAG, "AXP2101 not answering at 0x34: %s", esp_err_to_name(e));
    return e;
}

void power_read(int *pct, bool *charging)
{
    *pct = -1;
    *charging = false;
    if (!s_dev) return;
    uint8_t s1 = 0, s2 = 0, p = 0;
    if (rd(REG_STATUS1, &s1) != ESP_OK || !(s1 & (1u << 3))) return;
    if (rd(REG_BAT_PERCENT, &p) == ESP_OK && p <= 100) *pct = p;
    if (rd(REG_STATUS2, &s2) == ESP_OK) *charging = ((s2 >> 5) & 0x03) == 0x01;
}

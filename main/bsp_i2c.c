/**
 * @file    bsp_i2c.c
 * @brief   I²C 总线（触摸 0x3B 与 TCA9538 拨码 0x70 共用 18/17）
 */
#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "bsp_i2c.h"
#include "user_config.h"

static const char *TAG = "bsp_i2c";

static i2c_master_bus_handle_t s_bus       = NULL;
static i2c_master_dev_handle_t s_touch_dev = NULL;

esp_err_t bsp_i2c_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .clk_source        = I2C_CLK_SRC_DEFAULT,
        .i2c_port          = BSP_I2C_PORT,
        .scl_io_num        = BSP_PIN_I2C_SCL,
        .sda_io_num        = BSP_PIN_I2C_SDA,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,   /* 板上有 R19/R20 2.2k，内部上拉只是兜底 */
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "i2c bus init failed");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = BSP_TP_ADDR,
        .scl_speed_hz    = BSP_I2C_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_touch_dev), TAG, "add touch dev failed");

    return ESP_OK;
}

i2c_master_bus_handle_t bsp_i2c_bus(void)
{
    return s_bus;
}

i2c_master_dev_handle_t bsp_touch_i2c_dev(void)
{
    return s_touch_dev;
}

int bsp_i2c_scan(void)
{
    if (!s_bus) {
        return 0;
    }

    /* 只探两个已知地址。
     * 原来扫 0x08~0x77 共 112 个地址，每个 20 ms 超时 → 最坏要 2.2 秒，
     * 这段时间里界面还没出来，看着就像"上电卡住了"。 */
    static const struct {
        uint8_t     addr;
        const char *name;
    } devs[] = {
        { BSP_TP_ADDR,  "AXS15231B 触摸" },
        { BSP_EXP_ADDR, "TCA9538 扩展器/拨码" },
    };

    int found = 0;
#if BSP_LCD_DIAGNOSTICS
    ESP_LOGI(TAG, "[DIAG] before probe SDA(IO17)=%d SCL(IO18)=%d",
             gpio_get_level(BSP_PIN_I2C_SDA), gpio_get_level(BSP_PIN_I2C_SCL));
#endif
    for (size_t i = 0; i < sizeof(devs) / sizeof(devs[0]); i++) {
        esp_err_t err = i2c_master_probe(s_bus, devs[i].addr, 20);
#if BSP_LCD_DIAGNOSTICS
        ESP_LOGI(TAG, "[DIAG] probe 0x%02X=%s SDA=%d SCL=%d", devs[i].addr, esp_err_to_name(err),
                 gpio_get_level(BSP_PIN_I2C_SDA), gpio_get_level(BSP_PIN_I2C_SCL));
#endif
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "I²C 0x%02X  %s", devs[i].addr, devs[i].name);
            found++;
        } else {
            ESP_LOGW(TAG, "I²C 0x%02X  %s 无应答", devs[i].addr, devs[i].name);
        }
    }
    return found;
}

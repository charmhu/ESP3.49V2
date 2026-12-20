/**
 * @file    main.c
 * @brief   ESP32-S3-LCD-3.49 V2.0 —— 横屏 640x172 界面
 *
 * 上电顺序（按硬件风险排序，不要随意改）：
 *   1. 关闭背光
 *   2. 屏复位 + QSPI 初始化 + 清屏
 *   3. I²C 初始化 + 扫描
 *   4. LVGL 起来（转 90° 横屏）
 *   5. 触摸输入
 *   6. 建界面
 */
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "app_ui.h"
#include "bsp_i2c.h"
#include "bsp_lcd.h"
#include "bsp_rs485.h"
#include "bsp_touch.h"
#include "user_config.h"

static const char *TAG = "app";

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:  return "上电复位";
    case ESP_RST_SW:       return "软件重启";
    case ESP_RST_PANIC:    return "崩溃/assert 复位";
    case ESP_RST_INT_WDT:  return "中断看门狗复位";
    case ESP_RST_TASK_WDT: return "任务看门狗复位";
    case ESP_RST_WDT:      return "看门狗复位";
    case ESP_RST_BROWNOUT: return "掉电/电压跌落复位（查供电与背光电流）";
    case ESP_RST_DEEPSLEEP:return "深睡唤醒";
    case ESP_RST_EXT:      return "外部引脚复位";
    case ESP_RST_SDIO:     return "SDIO 复位";
    case ESP_RST_USB:      return "USB 外设复位（用 RTS/DTR 触发，或 USB 重新枚举）";
    case ESP_RST_JTAG:     return "JTAG 复位";
    case ESP_RST_EFUSE:    return "efuse 错误复位";
    case ESP_RST_PWR_GLITCH: return "电源毛刺复位";
    case ESP_RST_CPU_LOCKUP: return "CPU 死锁复位";
    default:               return "未知";
    }
}

static void print_sysinfo(void)
{
    esp_chip_info_t chip = {0};
    esp_chip_info(&chip);

    size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t int_free    = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);

    ESP_LOGI(TAG, "芯片: ESP32-S3, %d core(s), rev v%d.%d",
             chip.cores, chip.revision / 100, chip.revision % 100);
    ESP_LOGI(TAG, "PSRAM: %u KB   内部RAM剩余: %u KB",
             (unsigned)(psram_total / 1024), (unsigned)(int_free / 1024));

    /* 这一行是判断「卡一会儿又好了」的关键：
     * 如果每次都显示看门狗/掉电复位，说明系统在反复重启，
     * 而不是界面渲染慢。 */
    ESP_LOGW(TAG, "复位原因: %s", reset_reason_str(esp_reset_reason()));

    if (psram_total == 0) {
        ESP_LOGW(TAG, "PSRAM 没有初始化成功！整帧缓冲依赖 PSRAM，请确认模组是 N16R8");
    }
}

#if BSP_LCD_DIAGNOSTICS
static void test_lcd_recovery(void)
{
    if (!bsp_lcd_lvgl_lock(1000)) {
        ESP_LOGE(TAG, "[DIAG] LCD reset skipped: LVGL lock timeout");
        return;
    }
    ESP_LOGI(TAG, "[DIAG] BEFORE LCD RESET: SDA=%d SCL=%d RST=%d",
             gpio_get_level(BSP_PIN_I2C_SDA), gpio_get_level(BSP_PIN_I2C_SCL),
             gpio_get_level(BSP_PIN_LCD_RST));
    bsp_lcd_backlight_set(0);
    esp_err_t err = bsp_lcd_test_reset();
    ESP_LOGI(TAG, "[DIAG] AFTER LCD RESET: %s", esp_err_to_name(err));
    bsp_i2c_scan();
    bsp_lcd_lvgl_unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "[DIAG] LCD 恢复测试失败，背光保持关闭");
        return;
    }
    bsp_lcd_backlight_ramp(BSP_BL_MAX_PERCENT, 300);
    ESP_LOGI(TAG, "[DIAG] UI AFTER RESET: N=normal S=snow B=black");
}
#endif

void app_main(void)
{
    bsp_lcd_backlight_init();
    esp_err_t lcd_err = bsp_lcd_init();
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "==============================================================");
    ESP_LOGI(TAG, "  %s", BSP_BOARD_NAME);
    ESP_LOGI(TAG, "  屏  : AXS15231B 原生 %dx%d  →  逻辑 %dx%d（转 90° 横屏）",
             BSP_LCD_H_RES, BSP_LCD_V_RES, APP_UI_H_RES, APP_UI_V_RES);
    ESP_LOGI(TAG, "  CS=IO%d SCLK=IO%d D0..D3=IO%d/%d/%d/%d  RST=IO%d  BL=IO%d",
             BSP_PIN_LCD_CS, BSP_PIN_LCD_PCLK,
             BSP_LCD_DATA0_PIN, BSP_LCD_DATA1_PIN, BSP_LCD_DATA2_PIN, BSP_LCD_DATA3_PIN,
             BSP_PIN_LCD_RST, BSP_PIN_LCD_BL);
    ESP_LOGI(TAG, "==============================================================");
    print_sysinfo();

    if (lcd_err != ESP_OK) {
        ESP_LOGE(TAG, "LCD 启动失败，背光保持关闭：%s", esp_err_to_name(lcd_err));
        return;
    }

    /* ---------- 3. I²C ---------- */
    ESP_ERROR_CHECK(bsp_i2c_init());
    bsp_i2c_scan();

    /* ---------- 3.5 RS485（Modbus RTU 从站） ----------
     * 与显示、触摸完全独立：失败只影响通信，不影响界面。 */
    if (bsp_rs485_init() != ESP_OK) {
        ESP_LOGW(TAG, "RS485 初始化失败（显示与触摸不受影响）");
    }

#if BSP_LCD_DIAGNOSTICS
    ESP_LOGI(TAG, "[DIAG] Direct DMA: RED GREEN BLUE WHITE BLACK, no LVGL");
    if (bsp_lcd_test_colors() != ESP_OK) {
        return;
    }
#endif

    /* ---------- 4. LVGL ---------- */
    lcd_err = bsp_lcd_lvgl_init();
    if (lcd_err != ESP_OK) {
        ESP_LOGE(TAG, "LVGL 初始化失败，背光保持关闭：%s", esp_err_to_name(lcd_err));
        return;
    }

    /* ---------- 5. 触摸 ---------- */
    if (bsp_touch_init(bsp_lcd_display()) != ESP_OK) {
        ESP_LOGW(TAG, "触摸初始化失败（不影响显示，继续）");
    }

    /* ---------- 6. 界面 ---------- */
    app_ui_init();

    /* ---------- 7. UI 首帧发送成功后才点背光 ---------- */
    lcd_err = bsp_lcd_lvgl_start();
    if (lcd_err != ESP_OK) {
        ESP_LOGE(TAG, "UI 启动失败，背光保持关闭：%s", esp_err_to_name(lcd_err));
        return;
    }
    bsp_lcd_backlight_ramp(BSP_BL_MAX_PERCENT, 300);


#if BSP_LCD_DIAGNOSTICS
    ESP_LOGI(TAG, "[DIAG] UI BEFORE RESET: N=normal S=snow B=black; LCD reset once in 15s");
    const TickType_t ui_start = xTaskGetTickCount();
    bool reset_pending = true;
#else
    ESP_LOGI(TAG, "===== 已就绪：长按屏幕中央 %d ms 进入设置 =====", APP_LONGPRESS_MS);
#endif

    for (;;) {
        TickType_t wait = pdMS_TO_TICKS(APP_HEARTBEAT_MS > 0 ? APP_HEARTBEAT_MS : 5000);
#if BSP_LCD_DIAGNOSTICS
        if (reset_pending) {
            TickType_t elapsed = xTaskGetTickCount() - ui_start;
            if (elapsed >= pdMS_TO_TICKS(15000)) {
                reset_pending = false;
                test_lcd_recovery();
            } else if (wait > pdMS_TO_TICKS(15000) - elapsed) {
                wait = pdMS_TO_TICKS(15000) - elapsed;
            }
        }
#endif
        vTaskDelay(wait);
#if APP_HEARTBEAT_MS > 0
        ESP_LOGI(TAG, "[心跳] 背光=%u%%  QSPI失败=%u  触摸失败=%u  485收=%u 485发=%u  内部RAM=%uKB",
                 (unsigned)bsp_lcd_backlight_get(),
                 (unsigned)bsp_lcd_draw_fail_count(),
                 (unsigned)bsp_touch_fail_count(),
                 (unsigned)bsp_rs485_rx_frames(),
                 (unsigned)bsp_rs485_tx_frames(),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
#endif
    }
}

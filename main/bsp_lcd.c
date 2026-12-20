/**
 * @file    bsp_lcd.c
 * @brief   AXS15231B 172x640 QSPI 屏 + AP3032 背光 + LVGL v9 端口（横屏 640x172）
 *
 * 与微雪 10_LVGL_V9_Test 的对应关系：
 *   · QSPI 总线 / panel_io / panel 配置：照搬（命令 32bit、参数 8bit、mode 3、quad_mode）
 *   · 复位：微雪走 TCA9554 P5，本板 GPIO15 直连
 *   · 背光：微雪是「扩展器使能 + IO42 PWM」两段，本板只有 IO8 一路 PWM
 *   · 旋转：软件旋转（ESP32-S3 的 sw 后端不支持 matrix rotation）
 *
 * ⚠ 不要"优化"成局部刷新：
 *   esp_lcd_axs15231b 在 QSPI 下只发 CASET、不发 RASET，行地址靠面板内部指针
 *   顺序推进。所以只能整宽（0..172）、从 y=0 连续往下写，LVGL 必须是 FULL 模式。
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_axs15231b.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "lvgl.h"

#include "bsp_lcd.h"
#include "user_config.h"

static const char *TAG = "bsp_lcd";

static esp_lcd_panel_handle_t    s_panel          = NULL;
static esp_lcd_panel_io_handle_t s_io             = NULL;
static SemaphoreHandle_t         s_flush_sem      = NULL;
static lv_display_t             *s_disp           = NULL;
static SemaphoreHandle_t         s_lvgl_mux       = NULL;
static uint8_t                  *s_dma_buf        = NULL;
static uint8_t                   s_bl_percent     = 0;
static uint32_t                  s_draw_fail_cnt  = 0;

static bool                      s_dma_pending    = false;
static esp_err_t                 s_flush_result   = ESP_ERR_INVALID_STATE;
static int                       s_start_attempt  = 0;
#define LCD_START_ATTEMPTS 4   /* 首次 + 3 次重试 */

#if BSP_LCD_TE_SYNC
static bool                      s_te_enabled     = true;   /* 运行时看门狗，失败几次就关掉 */
static int                       s_te_fail        = 0;
#endif

#define BSP_LCD_CHUNKS (BSP_LCD_V_RES / BSP_LCD_DMA_CHUNK_LINES)
#if (BSP_LCD_V_RES % BSP_LCD_DMA_CHUNK_LINES) != 0
#error "BSP_LCD_DMA_CHUNK_LINES 必须能整除 BSP_LCD_V_RES"
#endif

/* =====================================================================
 * 背光
 * ===================================================================== */
void bsp_lcd_backlight_init(void)
{
    ledc_timer_config_t timer_cfg = {
        .speed_mode      = LEDC_LOW_SPEED_MODE,
        .duty_resolution = BSP_BL_PWM_RES,
        .timer_num       = BSP_BL_LEDC_TIMER,
        .freq_hz         = BSP_BL_PWM_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_cfg));

    ledc_channel_config_t ch_cfg = {
        .gpio_num   = BSP_PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = BSP_BL_LEDC_CH,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = BSP_BL_LEDC_TIMER,
        .duty       = 0,            /* 关键：上电背光必须是灭的 */
        .hpoint     = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ch_cfg));

    s_bl_percent = 0;
    ESP_LOGI(TAG, "背光 PWM：IO%d  %d Hz / %d bit，初始 0%%（灭）",
             BSP_PIN_LCD_BL, BSP_BL_PWM_HZ, BSP_BL_PWM_BITS);
}

void bsp_lcd_backlight_set(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    if (percent > BSP_BL_MAX_PERCENT) {
        percent = BSP_BL_MAX_PERCENT;
    }
    const uint32_t max_duty = (1u << BSP_BL_PWM_BITS) - 1u;
    uint32_t duty = (uint32_t)(((uint64_t)max_duty * percent) / 100u);

    ledc_set_duty(LEDC_LOW_SPEED_MODE, BSP_BL_LEDC_CH, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BSP_BL_LEDC_CH);
    s_bl_percent = percent;
}

uint8_t bsp_lcd_backlight_get(void)
{
    return s_bl_percent;
}

void bsp_lcd_backlight_ramp(uint8_t target_percent, uint32_t duration_ms)
{
    if (target_percent > 100) {
        target_percent = 100;
    }
    const int steps     = 40;
    const uint32_t tick = (duration_ms / steps) + 1;

    uint8_t from = s_bl_percent;
    for (int i = 1; i <= steps; i++) {
        int v = (int)from + ((int)target_percent - (int)from) * i / steps;
        if (v < 0) {
            v = 0;
        }
        bsp_lcd_backlight_set((uint8_t)v);
        vTaskDelay(pdMS_TO_TICKS(tick));
    }
    bsp_lcd_backlight_set(target_percent);
}

/* =====================================================================
 * 复位 / 面板
 * ===================================================================== */
static void lcd_hold_reset(void)
{
    ESP_ERROR_CHECK(gpio_set_level(BSP_PIN_LCD_RST, 0));
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BSP_PIN_LCD_RST),
        /* 用 INPUT_OUTPUT：纯 OUTPUT 会让 IDF 关掉输入通路，之后读回恒 0 */
        .mode         = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,   /* 板上已有 R30 10k */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    ESP_ERROR_CHECK(gpio_set_level(BSP_PIN_LCD_RST, 0));
}

/* 保留微雪例程的两条命令，延长上电稳定时间。
 * 注意：一旦传了 init_cmds，esp_lcd_axs15231b 会**整表替换**内置默认表。 */
#if BSP_LCD_USE_MIN_INIT
static const axs15231b_lcd_init_cmd_t s_lcd_init_cmds[] = {
    {0x11, (uint8_t []){0x00}, 0, 200},   /* Sleep Out */
    {0x29, (uint8_t []){0x00}, 0, 100},   /* Display On */
};
#endif

static bool lcd_trans_done_cb(esp_lcd_panel_io_handle_t panel_io,
                              esp_lcd_panel_io_event_data_t *edata,
                              void *user_ctx)
{
    BaseType_t high_task_woken = pdFALSE;
    if (s_flush_sem) {
        xSemaphoreGiveFromISR(s_flush_sem, &high_task_woken);
    }
    return high_task_woken == pdTRUE;
}

static esp_err_t lcd_bus_init_once(void)
{
    if (s_flush_sem) {
        return ESP_OK;
    }
    s_flush_sem = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_flush_sem, ESP_ERR_NO_MEM, TAG, "create flush sem failed");

    spi_bus_config_t bus_cfg = {
        .sclk_io_num  = BSP_PIN_LCD_PCLK,
        .data0_io_num = BSP_LCD_DATA0_PIN,
        .data1_io_num = BSP_LCD_DATA1_PIN,
        .data2_io_num = BSP_LCD_DATA2_PIN,
        .data3_io_num = BSP_LCD_DATA3_PIN,
        .max_transfer_sz = BSP_LCD_CHUNK_BYTES,
    };
    return spi_bus_initialize(BSP_LCD_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
}

/* 直接发一条 MIPI DCS 命令（QSPI 下命令通道是 32 位：首字节 0x02 + 命令字） */
static esp_err_t lcd_raw_cmd(uint8_t cmd, const uint8_t *data, size_t len)
{
    int lcd_cmd = (int)((0x02U << 24) | ((uint32_t)cmd << 8));
    return esp_lcd_panel_io_tx_param(s_io, lcd_cmd, data, len);
}

/* 超时不代表 DMA 已停止，必须等原回调后再复用缓冲。 */
static esp_err_t lcd_wait_dma(void)
{
    if (s_dma_pending) {
        ESP_RETURN_ON_FALSE(xSemaphoreTake(s_flush_sem, pdMS_TO_TICKS(BSP_LCD_CHUNK_TIMEOUT_MS)) == pdTRUE,
                            ESP_ERR_TIMEOUT, TAG, "LCD DMA 超时");
        s_dma_pending = false;
    }
    return ESP_OK;
}

static esp_err_t lcd_send_chunk(int y_start)
{
    const int y_end = y_start + BSP_LCD_DMA_CHUNK_LINES;
    uint8_t p[4] = {
        (uint8_t)(y_start >> 8), (uint8_t)y_start,
        (uint8_t)((y_end - 1) >> 8), (uint8_t)(y_end - 1),
    };
    ESP_RETURN_ON_ERROR(lcd_raw_cmd(0x2B, p, sizeof(p)), TAG, "RASET y=%d", y_start);
    ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(s_panel, 0, y_start, BSP_LCD_H_RES, y_end, s_dma_buf),
                        TAG, "draw y=%d", y_start);
    s_dma_pending = true;
    return lcd_wait_dma();
}

/* =====================================================================
 * TE（帧同步）
 * ---------------------------------------------------------------------
 * 0x35 打开 TE 输出，参数 0x00 = 只在 V-blank 拉高。
 * 用轮询而不是中断：每帧最多等一帧时间，且不去碰全局 ISR service。
 * ===================================================================== */
#if BSP_LCD_TE_SYNC
static esp_err_t lcd_te_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BSP_PIN_LCD_TE),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,   /* R82 没贴时别让它浮空 */
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "TE GPIO");

    uint8_t p = 0x00;          /* 0x00 = V-blank only */
    return lcd_raw_cmd(0x35, &p, 1);
}

/** 等到 TE 的一个上升沿（进入 V-blank）。超时返回 false，不影响正常刷屏。 */
static bool lcd_te_wait(void)
{
    int64_t deadline = esp_timer_get_time() + 25000;   /* 25 ms 兜底 */
    int prev = gpio_get_level(BSP_PIN_LCD_TE);

    while (esp_timer_get_time() < deadline) {
        int cur = gpio_get_level(BSP_PIN_LCD_TE);
        if (prev == 0 && cur != 0) {
            return true;
        }
        prev = cur;
        esp_rom_delay_us(20);   /* V-blank 脉冲约 0.3~0.5 ms，20 us 足够抓到 */
    }
    return false;
}

#if BSP_LCD_DIAGNOSTICS
static void lcd_measure_te(void)
{
    int64_t first = 0;
    for (int edge = 0; edge <= 4; ++edge) {
        if (!lcd_te_wait()) {
            ESP_LOGW(TAG, "[DIAG] TE timeout after %d edges", edge);
            return;
        }
        if (edge == 0) {
            first = esp_timer_get_time();
        }
    }
    const int64_t elapsed = esp_timer_get_time() - first;
    if (elapsed > 0) {
        ESP_LOGI(TAG, "[DIAG] TE 4 periods=%lld us, approx %lld Hz",
                 (long long)elapsed, (long long)((4000000 + elapsed / 2) / elapsed));
    }
}
#endif
#endif

esp_lcd_panel_handle_t bsp_lcd_panel(void)
{
    return s_panel;
}

uint32_t bsp_lcd_draw_fail_count(void)
{
    return s_draw_fail_cnt;
}

static esp_err_t lcd_fill_color(uint16_t color);

static esp_err_t lcd_start_panel(bool require_te)
{
    ESP_RETURN_ON_ERROR(lcd_wait_dma(), TAG, "上次 DMA 未完成");
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_PIN_LCD_RST, 0), TAG, "RST low");
    vTaskDelay(pdMS_TO_TICKS(100));
#if BSP_LCD_DIAGNOSTICS
    ESP_LOGI(TAG, "[DIAG] RST asserted: IO%d=%d", BSP_PIN_LCD_RST, gpio_get_level(BSP_PIN_LCD_RST));
#endif
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_PIN_LCD_RST, 1), TAG, "RST high");
    vTaskDelay(pdMS_TO_TICKS(250));
#if BSP_LCD_DIAGNOSTICS
    ESP_LOGI(TAG, "[DIAG] RST released: IO%d=%d", BSP_PIN_LCD_RST, gpio_get_level(BSP_PIN_LCD_RST));
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init failed");
#if BSP_LCD_TE_SYNC
    ESP_RETURN_ON_ERROR(lcd_te_init(), TAG, "TE init failed");
    s_te_enabled = lcd_te_wait() && lcd_te_wait();
    s_te_fail = 0;
    if (!s_te_enabled) {
        ESP_LOGW(TAG, "未检测到连续 TE 边沿（IO%d），检查 R82 和面板初始化", BSP_PIN_LCD_TE);
        if (require_te) {
            return ESP_ERR_TIMEOUT;
        }
        ESP_LOGW(TAG, "本次关闭 TE 同步，继续检查清屏和首帧传输");
    } else {
        ESP_LOGI(TAG, "检测到连续 TE 边沿（IO%d）", BSP_PIN_LCD_TE);
#if BSP_LCD_DIAGNOSTICS
        lcd_measure_te();
#endif
    }
#endif
    ESP_RETURN_ON_ERROR(lcd_fill_color(0), TAG, "清屏失败");
    ESP_LOGI(TAG, "清屏数据发送完成（%dx%d）", BSP_LCD_H_RES, BSP_LCD_V_RES);
    return ESP_OK;
}

static esp_err_t lcd_start_with_retry(void)
{
    esp_err_t err = ESP_FAIL;
    while (s_start_attempt < LCD_START_ATTEMPTS) {
        ++s_start_attempt;
        err = lcd_start_panel(s_start_attempt == 1);
        if (err == ESP_OK) {
            break;
        }
        ESP_LOGW(TAG, "LCD 启动 %d/%d 失败：%s", s_start_attempt, LCD_START_ATTEMPTS, esp_err_to_name(err));
    }
    return err;
}

esp_err_t bsp_lcd_init(void)
{
    lcd_hold_reset();
    /* ⚠ 复位必须等 SPI 总线建好、CS 已被驱动为高之后再释放 RSTN，
     * 否则释放瞬间几根线全是高阻，浮空噪声会被当成命令打进去。 */
    ESP_RETURN_ON_ERROR(lcd_bus_init_once(), TAG, "spi bus init failed");

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num          = BSP_PIN_LCD_CS,
        .dc_gpio_num          = -1,                 /* QSPI 无 DC 线 */
        .spi_mode             = BSP_LCD_SPI_MODE,
        .pclk_hz              = BSP_LCD_PCLK_HZ,
        .trans_queue_depth    = 10,
        .on_color_trans_done  = lcd_trans_done_cb,
        .user_ctx             = NULL,
        .lcd_cmd_bits         = 32,                 /* QSPI 必须 32bit 命令 */
        .lcd_param_bits       = 8,
        .flags.quad_mode      = true,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BSP_LCD_HOST, &io_cfg, &s_io),
                        TAG, "new panel io failed");

    axs15231b_vendor_config_t vendor_cfg = {
#if BSP_LCD_USE_MIN_INIT
        .init_cmds      = s_lcd_init_cmds,
        .init_cmds_size = sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]),
#else
        .init_cmds      = NULL,      /* NULL/0 = 用组件内置全表 */
        .init_cmds_size = 0,
#endif
        .flags.use_qspi_interface = 1,
    };

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = -1,                        /* 复位已手动做过 */
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = BSP_LCD_BPP,
        .vendor_config  = &vendor_cfg,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_axs15231b(s_io, &panel_cfg, &s_panel),
                        TAG, "new panel failed");

    s_dma_buf = heap_caps_malloc(BSP_LCD_CHUNK_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(s_dma_buf, ESP_ERR_NO_MEM, TAG, "DMA 缓冲申请失败（需 %u B 内部 RAM）",
                        (unsigned)BSP_LCD_CHUNK_BYTES);
    ESP_RETURN_ON_ERROR(lcd_start_with_retry(), TAG, "LCD 启动失败");

    ESP_LOGI(TAG, "QSPI 屏就绪：原生 %dx%d  CS=IO%d SCLK=IO%d D0..D3=IO%d/%d/%d/%d  mode=%d  %u MHz",
             BSP_LCD_H_RES, BSP_LCD_V_RES,
             BSP_PIN_LCD_CS, BSP_PIN_LCD_PCLK,
             BSP_LCD_DATA0_PIN, BSP_LCD_DATA1_PIN, BSP_LCD_DATA2_PIN, BSP_LCD_DATA3_PIN,
             BSP_LCD_SPI_MODE, (unsigned)(BSP_LCD_PCLK_HZ / 1000000));
    return ESP_OK;
}

/* =====================================================================
 * LVGL（整帧渲染 + 每段旋转后搬运）
 * ===================================================================== */

#if BSP_LCD_ROTATE_90 && BSP_LCD_ROT_CUSTOM
/**
 * 把逻辑画面的一条竖条「转 90° + RGB565 字节交换」写进 s_dma_buf。
 *
 * ★ 性能要点（N16R8：8MB Octal PSRAM @80MHz，数据缓存仅 32KB）
 *   源缓冲在 PSRAM，而旋转本质是转置访问。如果按「列优先」读——固定一列，
 *   沿源行跨步读——每次读都会跨过一整条 32B cache line，却只用掉 2 字节，
 *   110,080 次读 ≈ 3.5MB 实际访存，缓存命中率接近 0。这是卡顿的主因。
 *
 *   这里改成「按源行顺序读」：同一行内 strip_w 个像素是连续的
 *   (strip_w*2 字节，正好几条 cache line)，命中率接近 100%，
 *   PSRAM 实际流量从 3.5MB 降到 220KB（约 16 倍）。
 *   写目标是内部 RAM，不经过数据缓存，所以散布写的代价可以忽略。
 *
 *   顺带把字节交换合进来，省掉原来对整帧 220KB 再做一次 PSRAM 读+写。
 */
static void rot90_swap_strip(const uint8_t *src, uint8_t *dst,
                             int32_t src_w, int32_t src_h,
                             int32_t x0, int32_t strip_w)
{
    uint16_t *d = (uint16_t *)dst;

    for (int32_t y = 0; y < src_h; y++) {
        const uint16_t *s = (const uint16_t *)(src + (uint32_t)y * (uint32_t)src_w * 2u) + x0;
        for (int32_t c = 0; c < strip_w; c++) {
            uint16_t v = s[c];
#if BSP_LCD_RGB565_SWAP
            v = (uint16_t)((v >> 8) | (v << 8));
#endif
            /* 目标：strip_w 行 x BSP_LCD_H_RES 列，行距 H_RES，列号 = 源行号 */
            d[(strip_w - 1 - c) * BSP_LCD_H_RES + y] = v;
        }
    }
}
#endif

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    /* ⚠ 关键：FULL 渲染模式下 draw_buf 里始终是整幅画面，
     * 而 area 只是本次的脏矩形（lv_refr.c:1402 传的是 refreshed_area），
     * 完全可能远小于整屏。所以几何一律按「显示器的逻辑分辨率」取，
     * 绝不能用 area 的宽高 —— 否则 px_map 会按脏矩形偏移，读到缓冲区外面，
     * 表现就是花屏。 */
    (void)area;

    const int32_t  src_w = (int32_t)lv_display_get_horizontal_resolution(disp);
    const int32_t  src_h = (int32_t)lv_display_get_vertical_resolution(disp);
    const uint32_t src_stride = lv_draw_buf_width_to_stride(src_w, LV_COLOR_FORMAT_RGB565);
    (void)src_stride;   /* 只有在 BSP_LCD_ROTATE_90 = 0 的分支里才用到 */

/* 快速旋转会自己把字节交换一起做掉；其余路径需要在这里整帧交换一次 */
#if (!BSP_LCD_ROTATE_90) || (!BSP_LCD_ROT_CUSTOM)
#if BSP_LCD_RGB565_SWAP
    lv_draw_sw_rgb565_swap(px_map, (uint32_t)src_w * (uint32_t)src_h);
#endif
#endif

#if BSP_LCD_TE_SYNC
    /* 把写入起点对齐到面板消隐期。
     * 安全阀：连等 3 次都等不到说明 TE 实际没输出（R82 没通 / 面板不接受 0x35），
     * 就本次运行永久关掉等待，绝不让它变成每帧白等 25 ms 的卡顿源。 */
    if (s_te_enabled) {
        if (lcd_te_wait()) {
            s_te_fail = 0;
        } else if (++s_te_fail >= 3) {
            s_te_enabled = false;
            ESP_LOGW(TAG, "等 TE 连续 %d 次超时，已关闭 TE 同步（IO%d 没有边沿：查 R82 与 0x35）",
                     s_te_fail, BSP_PIN_LCD_TE);
        }
    }
#endif

    const int64_t t_start = esp_timer_get_time();
    s_flush_result = lcd_wait_dma();

    for (int i = 0; i < BSP_LCD_CHUNKS && s_flush_result == ESP_OK; i++) {
        const int y = i * BSP_LCD_DMA_CHUNK_LINES;

#if BSP_LCD_ROTATE_90
        /* 逻辑画面 640x172 顺时针转 90° → 面板 172 列 x 640 行。
         * 第 y..y+63 行来自源缓冲的列区间 [src_w-(y+64), src_w-1-y]。 */
        const int32_t x0 = src_w - (y + BSP_LCD_DMA_CHUNK_LINES);
#if BSP_LCD_ROT_CUSTOM
        rot90_swap_strip(px_map, s_dma_buf, src_w, src_h, x0, BSP_LCD_DMA_CHUNK_LINES);
#else
        const uint8_t *tile = px_map + (uint32_t)x0 * 2u;
        const uint32_t dst_stride = lv_draw_buf_width_to_stride(BSP_LCD_H_RES, LV_COLOR_FORMAT_RGB565);
        lv_draw_sw_rotate(tile, s_dma_buf,
                          BSP_LCD_DMA_CHUNK_LINES, src_h,
                          src_stride, dst_stride,
                          LV_DISPLAY_ROTATION_90, LV_COLOR_FORMAT_RGB565);
#endif
#else
        memcpy(s_dma_buf, px_map + (uint32_t)y * src_stride, BSP_LCD_CHUNK_BYTES);
#endif

        s_flush_result = lcd_send_chunk(y);
    }
    if (s_flush_result != ESP_OK) {
        s_draw_fail_cnt++;
        ESP_LOGE(TAG, "整帧传输中断：%s", esp_err_to_name(s_flush_result));
    }

    /* 单帧耗时探针：正常应 < 40 ms（20MHz 下 SPI 本身约 22 ms）。
     * 超过 120 ms 说明不是渲染慢，而是 SPI 某段卡住了 —— 这行日志能把
     * 「卡 10 秒」到底是渲染、SPI 还是别的环节直接指出来。 */
    const int64_t cost_ms = (esp_timer_get_time() - t_start) / 1000;
    if (cost_ms > 120) {
        ESP_LOGW(TAG, "刷帧异常耗时 %lld ms", (long long)cost_ms);
    }

    /* lv_display_flush_ready() 不是 ISR 安全的，且在任务上下文调用，
     * 必须等所有分段都发完才能通知 LVGL 复用缓冲。 */
    lv_display_flush_ready(disp);
}

static void lvgl_tick_cb(void *arg)
{
    (void)arg;
    lv_tick_inc(2);
}

static void lvgl_task(void *arg)
{
    (void)arg;
    uint32_t delay_ms = 5;
    for (;;) {
        if (bsp_lcd_lvgl_lock(-1)) {
            delay_ms = lv_timer_handler();
            bsp_lcd_lvgl_unlock();
        }
        if (delay_ms > 500) {
            delay_ms = 500;
        } else if (delay_ms < 5) {
            delay_ms = 5;
        }
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

bool bsp_lcd_lvgl_lock(int32_t timeout_ms)
{
    if (!s_lvgl_mux) {
        return false;
    }
    TickType_t ticks = (timeout_ms < 0) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTake(s_lvgl_mux, ticks) == pdTRUE;
}

void bsp_lcd_lvgl_unlock(void)
{
    if (s_lvgl_mux) {
        xSemaphoreGive(s_lvgl_mux);
    }
}

static esp_err_t lcd_fill_color(uint16_t color)
{
#if BSP_LCD_RGB565_SWAP
    color = __builtin_bswap16(color);
#endif
    uint16_t *pixels = (uint16_t *)s_dma_buf;
    for (size_t i = 0; i < BSP_LCD_CHUNK_BYTES / sizeof(*pixels); ++i) {
        pixels[i] = color;
    }
    for (int i = 0; i < BSP_LCD_CHUNKS; i++) {
        const int y = i * BSP_LCD_DMA_CHUNK_LINES;
        ESP_RETURN_ON_ERROR(lcd_send_chunk(y), TAG, "纯色传输失败 y=%d", y);
    }
    return ESP_OK;
}

#if BSP_LCD_DIAGNOSTICS
esp_err_t bsp_lcd_test_colors(void)
{
    static const struct {
        const char *name;
        uint16_t color;
    } colors[] = {
        {"RED", 0xF800}, {"GREEN", 0x07E0}, {"BLUE", 0x001F},
        {"WHITE", 0xFFFF}, {"BLACK", 0x0000},
    };
    for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); ++i) {
        esp_err_t err = lcd_fill_color(colors[i].color);
        if (err != ESP_OK) {
            bsp_lcd_backlight_set(0);
            ESP_LOGE(TAG, "[DIAG] %s failed: %s", colors[i].name, esp_err_to_name(err));
            return err;
        }
        if (i == 0) {
            bsp_lcd_backlight_set(BSP_BL_MAX_PERCENT);
        }
        ESP_LOGI(TAG, "[DIAG] COLOR %s sent, hold 1s", colors[i].name);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    bsp_lcd_backlight_set(0);
    return ESP_OK;
}
#endif

esp_err_t bsp_lcd_lvgl_init(void)
{
    ESP_RETURN_ON_FALSE(s_panel && s_flush_sem, ESP_ERR_INVALID_STATE, TAG, "call bsp_lcd_init() first");

    lv_init();

    s_disp = lv_display_create(BSP_LCD_H_RES, BSP_LCD_V_RES);
    ESP_RETURN_ON_FALSE(s_disp, ESP_ERR_NO_MEM, TAG, "lv_display_create failed");

    /* 整帧双缓冲：各 220160 B，放 PSRAM。buf2 失败时退回单缓冲。 */
    void *buf1 = heap_caps_malloc(BSP_LCD_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    void *buf2 = heap_caps_malloc(BSP_LCD_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(buf1, ESP_ERR_NO_MEM, TAG,
                        "整帧缓冲申请失败（需 %u B PSRAM），先确认 PSRAM 是否正常",
                        (unsigned)BSP_LCD_FRAME_BYTES);
    if (!buf2) {
        ESP_LOGW(TAG, "第二块整帧缓冲申请失败，退回单缓冲模式");
    }

    lv_display_set_buffers(s_disp, buf1, buf2, BSP_LCD_FRAME_BYTES, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(s_disp, lvgl_flush_cb);
    lv_display_set_user_data(s_disp, s_panel);

#if BSP_LCD_ROTATE_90
    /* 必须在 set_buffers 之后调用：它会按旋转后的分辨率重建缓冲区与图层 */
    lv_display_set_rotation(s_disp, LV_DISPLAY_ROTATION_90);
#endif

    const esp_timer_create_args_t tick_args = {
        .callback = lvgl_tick_cb,
        .name     = "lvgl_tick",
    };
    esp_timer_handle_t tick_timer = NULL;
    ESP_RETURN_ON_ERROR(esp_timer_create(&tick_args, &tick_timer), TAG, "tick timer create failed");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(tick_timer, 2 * 1000), TAG, "tick timer start failed");

    s_lvgl_mux = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lvgl_mux, ESP_ERR_NO_MEM, TAG, "lvgl mutex create failed");

    ESP_LOGI(TAG, "LVGL v9 端口就绪：逻辑 %dx%d（%s），整帧 %u B x%d 缓冲，DMA 分段 %d 行 x%d",
             (int)lv_display_get_horizontal_resolution(s_disp),
             (int)lv_display_get_vertical_resolution(s_disp),
             BSP_LCD_ROTATE_90 ? "横屏 90°" : "原生",
             (unsigned)BSP_LCD_FRAME_BYTES, buf2 ? 2 : 1,
             BSP_LCD_DMA_CHUNK_LINES, BSP_LCD_CHUNKS);
    return ESP_OK;
}

static esp_err_t lcd_redraw_ui(void)
{
    s_flush_result = ESP_ERR_INVALID_STATE;
    lv_obj_invalidate(lv_display_get_screen_active(s_disp));
    lv_refr_now(s_disp);
    return s_flush_result;
}

#if BSP_LCD_DIAGNOSTICS
esp_err_t bsp_lcd_test_reset(void)
{
#if BSP_LCD_TE_SYNC
    lcd_measure_te();
#endif
    ESP_RETURN_ON_ERROR(lcd_start_panel(false), TAG, "[DIAG] LCD reset failed");
    ESP_RETURN_ON_ERROR(lcd_redraw_ui(), TAG, "[DIAG] UI redraw failed");
    return ESP_OK;
}
#endif

esp_err_t bsp_lcd_lvgl_start(void)
{
    /* UI 建好后才同步刷新，避免把 LVGL 默认空白页当作首帧。 */
    for (;;) {
        if (lcd_redraw_ui() == ESP_OK) {
            break;
        }
        ESP_LOGW(TAG, "UI 首帧 %d/%d 失败：%s", s_start_attempt, LCD_START_ATTEMPTS, esp_err_to_name(s_flush_result));
        if (s_start_attempt >= LCD_START_ATTEMPTS) {
            return s_flush_result;
        }
        ESP_RETURN_ON_ERROR(lcd_start_with_retry(), TAG, "首帧前重新初始化失败");
    }
    ESP_LOGI(TAG, "UI 首帧发送完成");
    BaseType_t ok = xTaskCreatePinnedToCore(lvgl_task, "lvgl", 16 * 1024, NULL, 2, NULL, 0);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "lvgl task create failed");
    return ESP_OK;
}

lv_display_t *bsp_lcd_display(void)
{
    return s_disp;
}

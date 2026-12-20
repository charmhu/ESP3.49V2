/**
 * @file    bsp_touch.c
 * @brief   AXS15231B 触摸读取
 *
 * 协议与微雪例程完全一致（同一颗屏内触摸 IC）：
 *   写 0xB5 0xAB 0xA5 0x5A 0x00 0x00 0x00 0x0E 0x00 0x00 0x00
 *   读 32 字节 → buf[1] = 手指数(1~4)
 *                X = ((buf[2] & 0x0F) << 8) | buf[3]
 *                Y = ((buf[4] & 0x0F) << 8) | buf[5]
 *
 * 本板差异：
 *   · 触摸 I²C 与 TCA9538 共用 18/17（微雪是独立一路给触摸、另一路 48/47 给扩展器）
 *   · TP_INT 直连 IO16（微雪经 TCA9554 读）。本工程不依赖 INT，只打印电平：
 *     INT 一旦配错会导致"完全摸不动"，而 20ms 轮询一次的成本可以忽略。
 */
#include <string.h>
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "bsp_i2c.h"
#include "bsp_touch.h"
#include "user_config.h"

static const char *TAG = "bsp_touch";

#if BSP_TP_ENABLE

static i2c_master_dev_handle_t s_tp_dev       = NULL;   /* bsp_i2c 建好的（400 kHz） */
static i2c_master_dev_handle_t s_tp_dev_slow  = NULL;   /* 备用 100 kHz */
static i2c_master_dev_handle_t s_tp_active    = NULL;   /* 探测后选中的设备 */
static int      s_read_mode  = -1;                      /* 0=重复起始  1=分开发 */
static uint32_t s_fail_cnt   = 0;
static bool     s_offline    = false;

#if BSP_TP_DEBUG_LOG
static int64_t  s_last_log_us = 0;   /* 仅在开日志时用于限流 */
#endif

static bool        s_last_pressed = false;
static lv_point_t  s_last_point   = {0, 0};

#define TP_FAIL_LIMIT   5       /* 连续 5 次读失败就判离线，别让 I²C 超时拖垮 LVGL */

/** 按指定方式读一次触摸数据，返回原始 esp_err_t。
 *  返回码能直接区分故障性质：
 *    0x101 ESP_FAIL / 0x105 = 从机 NACK（地址或数据阶段被拒）
 *    0x107 ESP_ERR_TIMEOUT  = 超时（SCL 被拉住）
 *  两种含义完全不同，日志里必须看到原始码才不用猜。 */
static esp_err_t tp_read_once(i2c_master_dev_handle_t dev, int mode, uint8_t *rx, size_t rx_len, int timeout_ms)
{
    static const uint8_t cmd[11] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x0E, 0x00, 0x00, 0x00};
    if (!dev) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mode == 0) {
        return i2c_master_transmit_receive(dev, cmd, sizeof(cmd), rx, rx_len, timeout_ms);
    }
    esp_err_t err = i2c_master_transmit(dev, cmd, sizeof(cmd), timeout_ms);
    if (err != ESP_OK) {
        return err;
    }
    esp_rom_delay_us(2000);   /* 给触摸 IC 准备数据的窗口 */
    return i2c_master_receive(dev, rx, rx_len, timeout_ms);
}

/** 连续读 3 次都成功才算这种读法真的可用。
 *  只成功一次很可能是侥幸（实测 400k+分开发 就是第一次成功、之后全 NAK），
 *  所以必须连读验证，否则会选中一个假可用的模式。 */
static bool tp_probe_mode(i2c_master_dev_handle_t dev, int mode)
{
    uint8_t buf[32];
    if (!dev) {
        return false;
    }
    for (int k = 0; k < 3; k++) {
        if (tp_read_once(dev, mode, buf, sizeof(buf), 20) != ESP_OK) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return true;
}

/** 依次试 4 种读法，选第一个连续 3 次都成功的。成功返回 true。 */
static bool tp_select_mode(void)
{
    const struct {
        i2c_master_dev_handle_t dev;
        int         mode;
        int         khz;
        const char *mname;
    } cand[4] = {
        { s_tp_dev,      0, 400, "重复起始" },
        { s_tp_dev,      1, 400, "分开发"   },
        { s_tp_dev_slow, 0, 100, "重复起始" },
        { s_tp_dev_slow, 1, 100, "分开发"   },
    };

    esp_err_t errs[4] = { ESP_OK, ESP_OK, ESP_OK, ESP_OK };

    for (int i = 0; i < 4; i++) {
        if (!cand[i].dev) {
            continue;
        }
        if (tp_probe_mode(cand[i].dev, cand[i].mode)) {
            s_tp_active = cand[i].dev;
            s_read_mode = cand[i].mode;
            s_fail_cnt  = 0;
            s_offline   = false;
            ESP_LOGI(TAG, "触摸读法可用：%d kHz + %s（连续 3 次成功）", cand[i].khz, cand[i].mname);
            return true;
        }
        uint8_t tmp[32];
        errs[i] = tp_read_once(cand[i].dev, cand[i].mode, tmp, sizeof(tmp), 20);
    }

    /* 一行汇总，把四种读法各自的返回码打出来 —— 下次日志就能直接定案：
     *   0x101/0x105 = 从机 NACK（协议/地址不对）
     *   0x107       = 超时（SCL 被拉住）
     *   0x10A       = 参数错误 */
    ESP_LOGW(TAG, "触摸 4 种读法均失败：400k重复=0x%X 400k分开=0x%X 100k重复=0x%X 100k分开=0x%X",
             (unsigned)errs[0], (unsigned)errs[1], (unsigned)errs[2], (unsigned)errs[3]);
    return false;
}

static bool tp_transfer(uint8_t *rx, size_t rx_len)
{
    if (!s_tp_active || s_read_mode < 0) {
        return false;
    }
    if (tp_read_once(s_tp_active, s_read_mode, rx, rx_len, 20) != ESP_OK) {
        if (s_fail_cnt < 0xFFFFFFFFu) {
            s_fail_cnt++;
        }
        if (s_fail_cnt == TP_FAIL_LIMIT) {
            s_offline = true;
            ESP_LOGE(TAG, "触摸连续 %u 次无应答，判定离线（查 0x3B 是否在线、FPC 是否插到位）",
                     (unsigned)s_fail_cnt);
        }
        return false;
    }
    s_fail_cnt = 0;
    s_offline  = false;
    return true;
}

bool bsp_touch_read_raw(uint16_t *raw_x, uint16_t *raw_y, bool *pressed)
{
    uint8_t buf[32] = {0};
    if (!tp_transfer(buf, sizeof(buf))) {
        if (raw_x) *raw_x = 0;
        if (raw_y) *raw_y = 0;
        if (pressed) *pressed = false;
        return false;
    }

    uint16_t x = (((uint16_t)buf[2] & 0x0F) << 8) | (uint16_t)buf[3];
    uint16_t y = (((uint16_t)buf[4] & 0x0F) << 8) | (uint16_t)buf[5];
    /* buf[1] 是触点数。必须精确等于 1：
     * 实测空闲包为 03 03 03 03 03 03（buf[1]=0x03），
     * 用 ">0 && <5" 会把它误判成按下，导致没有抬起事件、
     * 短按不出 CLICKED、长按计时被打断。 */
    bool down  = (buf[1] == 0x01);

#if BSP_TP_DEBUG_LOG
    /* 打印原始字节：用于确认 buf[1] 是否真的是「手指数」，
     * 以及 X/Y 的量程是 0~639 还是 0~4095。
     * 按下时 200 ms 打一次，静止时 500 ms 打一次（不刷爆串口）。 */
    static int64_t s_last_dump_us = 0;
    int64_t dump_now = esp_timer_get_time();
    int64_t dump_gap = down ? 200000 : 500000;
    if ((dump_now - s_last_dump_us) > dump_gap) {
        s_last_dump_us = dump_now;
        ESP_LOGI(TAG, "raw: %02X %02X %02X %02X %02X %02X  down=%d",
                 buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], (int)down);
    }
#endif

    if (raw_x) *raw_x = x;
    if (raw_y) *raw_y = y;
    if (pressed) *pressed = down;
    return true;
}

/** 原生坐标 → 屏幕坐标（竖屏 172x640） */
static void tp_map(uint16_t raw_x, uint16_t raw_y, int32_t *out_x, int32_t *out_y)
{
#if BSP_TP_SWAP_XY
    int32_t sx = (int32_t)raw_y;
    int32_t sy = (BSP_LCD_V_RES - 1) - (int32_t)raw_x;
#else
    int32_t sx = (int32_t)raw_x;
    int32_t sy = (int32_t)raw_y;
#endif

#if BSP_TP_FLIP_X
    sx = (BSP_LCD_H_RES - 1) - sx;
#endif
#if BSP_TP_FLIP_Y
    sy = (BSP_LCD_V_RES - 1) - sy;
#endif

    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx > BSP_LCD_H_RES - 1) sx = BSP_LCD_H_RES - 1;
    if (sy > BSP_LCD_V_RES - 1) sy = BSP_LCD_V_RES - 1;

    *out_x = sx;
    *out_y = sy;
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;

    /* 判离线之后每 500 ms 仍重试一次：否则上电时序抖一下就会永久摸不动。
     * 每 4 次（约 2 秒）重新挑一次读法 —— 实测某种组合可能只是短暂可用。 */
    if (s_offline) {
        static int64_t s_next_retry_us = 0;
        static int     s_reprobe_tick  = 0;
        int64_t now = esp_timer_get_time();
        if (now < s_next_retry_us) {
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
        s_next_retry_us = now + 1000000;
        if (++s_reprobe_tick >= 10) {
            s_reprobe_tick = 0;
            if (!tp_select_mode()) {
                /* 只在最终汇总行里报，不再刷屏 */
            }
        }
    }

    static uint8_t s_up_streak = 0;      /* 「无手指」连续计数，用于抬起去抖 */
    uint16_t rx = 0, ry = 0;
    bool pressed = false;
    if (!bsp_touch_read_raw(&rx, &ry, &pressed)) {
        /* 单次读失败不要立刻报"抬起"，否则一次总线抖动会被 LVGL 当成一次点击，
         * 表现为"点一下触发两次"。沿用上一次状态即可。 */
        data->state = s_last_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        data->point = s_last_point;
        return;
    }

    /* AXS15231B 在「无有效触点」时会返回 (0x0303,0x0303)，按 172x640 量程换算
     * 就是 (771,771)。这类包必须当成「无手指」，否则坐标会被钳位到屏幕角落，
     * 触点就在真实位置和左上角之间来回跳，长按计时永远归零、点击也命中不了。 */
    if (rx > BSP_LCD_V_RES - 1 || ry > BSP_LCD_H_RES - 1) {
        pressed = false;
    }

    if (pressed) {
        s_up_streak = 0;
        int32_t sx = 0, sy = 0;
        tp_map(rx, ry, &sx, &sy);

        data->point.x = (lv_coord_t)sx;
        data->point.y = (lv_coord_t)sy;
        data->state   = LV_INDEV_STATE_PRESSED;
        s_last_point   = data->point;
        s_last_pressed = true;

#if BSP_TP_DEBUG_LOG
        int64_t now = esp_timer_get_time();
        if (now - s_last_log_us > 200000) {
            s_last_log_us = now;
            ESP_LOGI(TAG, "TP raw=(%u,%u) -> screen=(%d,%d)  INT=%d",
                     (unsigned)rx, (unsigned)ry, (int)sx, (int)sy, gpio_get_level(BSP_PIN_TP_INT));
        }
#endif
    } else {
        /* ---- 抬起去抖 ----
         * AXS15231B 在手指按住不动时会偶发一两帧误报「无手指」(buf[1]=0)。
         * 若立刻上报抬起，LVGL 会收到 RELEASED→PRESSED 的高频抖动，
         * 长按计时被反复清零（实测每 20~50 ms 抖一次，5 秒永远到不了）。
         * 这里连续 BSP_TP_RELEASE_DEBOUNCE 次读到「无手指」才判定真正抬起，
         * 中间沿用上一次的坐标与按下状态。 */
        if (s_up_streak < BSP_TP_RELEASE_DEBOUNCE) {
            s_up_streak++;
        }
        if (s_up_streak >= BSP_TP_RELEASE_DEBOUNCE) {
            data->state    = LV_INDEV_STATE_RELEASED;
            s_last_pressed = false;
        } else {
            data->state = LV_INDEV_STATE_PRESSED;
            data->point = s_last_point;
        }
    }
}

#endif /* BSP_TP_ENABLE：下列私有实现只在启用触摸时编译 */

esp_err_t bsp_touch_init(lv_display_t *disp)
{
#if !BSP_TP_ENABLE
    /* 触摸总开关关闭：不建 I²C 设备、不探测、不注册输入设备。
     * 界面照常显示，但不再有任何 I²C 失败开销，串口也不会被刷屏。 */
    (void)disp;
    ESP_LOGW(TAG, "触摸已禁用（BSP_TP_ENABLE=0）：界面只显示，不响应触控");
    return ESP_OK;
#else
    s_tp_dev = bsp_touch_i2c_dev();
    if (!s_tp_dev) {
        ESP_LOGE(TAG, "触摸设备句柄为空，请先调用 bsp_i2c_init()");
        return ESP_ERR_INVALID_STATE;
    }

    /* ---- 备用 100 kHz 句柄 ----
     * 这块屏的地址探测（只发地址、不带数据）在 400 kHz 下能 ACK，
     * 但读 32 字节会报 "I2C software timeout"。所以两种速率都备着。 */
    i2c_device_config_t slow_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = BSP_TP_ADDR,
        .scl_speed_hz    = 100000,
    };
    if (i2c_master_bus_add_device(bsp_i2c_bus(), &slow_cfg, &s_tp_dev_slow) != ESP_OK) {
        s_tp_dev_slow = NULL;
    }

    /* ---- 自动探测可用读法：4 种组合，每种要求连续 3 次成功 ---- */
    if (!tp_select_mode()) {
        /* 都不通也要留一条能跑的路径，避免后续空转 */
        s_tp_active = s_tp_dev;
        s_read_mode = 0;
        ESP_LOGE(TAG, "4 种读法全部失败：0x3B 能 ACK 但读不出数据，检查 FPC/上拉/供电");
    }

    /* TP_INT：开漏输入、板上 R21 10k 上拉；这里只做诊断读取 */
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BSP_PIN_TP_INT),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "TP_INT gpio config failed");

    uint16_t rx = 0, ry = 0;
    bool pressed = false;
    if (bsp_touch_read_raw(&rx, &ry, &pressed)) {
        ESP_LOGI(TAG, "触摸在线：0x%02X 首帧 raw=(%u,%u) pressed=%d  TP_INT(IO%d)=%d",
                 (unsigned)BSP_TP_ADDR, (unsigned)rx, (unsigned)ry, pressed,
                 BSP_PIN_TP_INT, gpio_get_level(BSP_PIN_TP_INT));
    } else {
        ESP_LOGW(TAG, "触摸 0x%02X 首帧无应答（不影响屏自检，先看 I²C 扫描结果）", (unsigned)BSP_TP_ADDR);
    }

    lv_indev_t *indev = lv_indev_create();
    if (!indev) {
        return ESP_ERR_NO_MEM;
    }
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
    if (disp) {
        lv_indev_set_display(indev, disp);
    }

    /* 默认采样周期 33 ms（LV_DEF_REFR_PERIOD）：快速点按会被整帧漏掉。
     * 这里改成 BSP_TP_READ_PERIOD_MS，明显更跟手。 */
    lv_timer_t *read_timer = lv_indev_get_read_timer(indev);
    if (read_timer) {
        lv_timer_set_period(read_timer, BSP_TP_READ_PERIOD_MS);
        ESP_LOGI(TAG, "触摸采样周期 %d ms（默认 33 ms）", BSP_TP_READ_PERIOD_MS);
    }
    return ESP_OK;
#endif /* BSP_TP_ENABLE */
}

/** 触摸是否被判为离线（连续读失败）。
 *  这两个接口必须无条件存在：main.c 的心跳会调用它们，
 *  而它们的内部状态 s_offline / s_fail_cnt 只在 BSP_TP_ENABLE=1 时才定义。 */
bool bsp_touch_offline(void)
{
#if BSP_TP_ENABLE
    return s_offline;
#else
    return true;    /* 触摸关闭，对外视作离线 */
#endif
}

uint32_t bsp_touch_fail_count(void)
{
#if BSP_TP_ENABLE
    return s_fail_cnt;
#else
    return 0;
#endif
}

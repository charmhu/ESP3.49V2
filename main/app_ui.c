/**
 * @file    app_ui.c
 * @brief   640x172 横屏界面：主界面 + 长按密码 + 设置界面
 *
 * 主界面按所选角色显示侧推或全回转数据。
 * 长按屏幕中央空白处 5 秒 → 密码框（hjh123）→ 设置界面。
 * 设置界面提供固件版本与 RS485 角色配置。
 */
#include <stdio.h>
#include <string.h>

#include "app_ui.h"
#include "user_config.h"

#ifdef LCD349_DESKTOP
#include "desktop.h"
#else
#include "esp_log.h"
#include "bsp_rs485.h"
#endif

LV_FONT_DECLARE(lv_font_zh16);
LV_FONT_DECLARE(lv_font_zh20);
LV_FONT_DECLARE(lv_font_zh24);
LV_FONT_DECLARE(lv_font_zh_roles20);
LV_IMAGE_DECLARE(hjh_splash);

static const char *TAG = "app_ui";

/* ---------------- 配色（取自 3.49.png 实测像素） ---------------- */
#define C_BG          0x000000     /* 主界面整体底色 */
#define C_BTN_GRAY    0x21272E     /* 同步 / 停止 底色 */
#define C_BTN_GRAY_BRD 0x2D353C    /* 灰按钮 1px 描边 */
#define C_BLUE        0x0884F8     /* 启动 底色 */
#define C_WHITE       0xFFFFFF
#define C_GRAY_TXT    0xB8C2CC     /* 灰按钮文字 */

#define C_CARD        0x15181C     /* 设置卡片底 */
#define C_CARD_BRD    0x252A30
#define C_DIM         0x5F666E
#define C_DIM2        0x8A929B
#define C_GREEN       0x35D07F
#define C_RED         0xEF4444
#define C_CYAN        0x00C7FF

/* ---------------- 主界面几何（3.49.png 实测） ---------------- */
#define MAIN_BTN_Y    30
#define MAIN_BTN_H    112

static lv_obj_t *s_scr_main;
static lv_obj_t *s_scr_set;
static lv_obj_t *s_main_btn[3];      /* 启动 / 同步 / 停止 */
static lv_obj_t *s_data_name[2];
static lv_obj_t *s_data_value[2];
static uint16_t  s_last_ctrl = 0x0001;   /* 最近一次已知的控制字，用于检测 Modbus 写 */

static lv_obj_t *s_overlay;          /* 密码弹窗 */
static lv_obj_t *s_dlg_title;
static lv_obj_t *s_ta;

static uint32_t s_press_tick;
static bool     s_pressing;
static uint32_t s_report_tick;      /* 长按进度日志用 */

/* 设置页里需要动态改写的状态文字 */
static lv_obj_t *s_ver_status;
static lv_obj_t *s_addr_value;
static lv_obj_t *s_addr_status;
static uint8_t   s_pending_addr;
static lv_obj_t *s_role_btn[4];

static const struct {
    uint8_t addr;
    const char *name;
} k_roles[] = {
    {4, "侧推前"}, {5, "侧推后"}, {6, "全回转左"}, {8, "全回转右"},
};

static void dialog_open(void);

/* =====================================================================
 * 通用小工具
 * ===================================================================== */
static lv_obj_t *label_new(lv_obj_t *parent, const char *txt, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

static lv_obj_t *card_new(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_bg_color(o, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, 14, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(C_CARD_BRD), 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *btn_new(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h,
                        const char *txt, const lv_font_t *font, uint32_t bg, uint32_t fg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(C_CARD_BRD), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);

    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
    lv_obj_center(l);
    return b;
}

/* =====================================================================
 * 主界面
 * ===================================================================== */

/* 长按检测：100 ms 轮询，不用 LVGL 内建 long_press（它的阈值是全局的） */
static void press_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_pressing) {
        return;
    }
    uint32_t held = lv_tick_elaps(s_press_tick);
    if (held >= APP_LONGPRESS_MS) {
        s_pressing = false;
        ESP_LOGI(TAG, "长按触发（%u ms），打开密码框", (unsigned)held);
        if (lv_screen_active() == s_scr_main) {
            dialog_open();
        }
    } else {
        /* 每秒报一次进度，用于确认事件确实到了定时器 */
        if (held - s_report_tick >= 1000) {
            s_report_tick = held;
            ESP_LOGI(TAG, "长按中 %u ms", (unsigned)held);
        }
    }
}

static void press_zone_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        s_press_tick = lv_tick_get();
        s_pressing   = true;
        s_report_tick = 0;
        ESP_LOGI(TAG, "热区按下，开始长按计时");
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_pressing) {
            ESP_LOGI(TAG, "热区松开，持续 %u ms", (unsigned)lv_tick_elaps(s_press_tick));
        }
        s_pressing = false;
    }
}

/* 把索引（0 启动 / 1 同步 / 2 停止）映射成按钮高亮 */
static void main_btn_highlight(int idx)
{
    for (int i = 0; i < 3; i++) {
        uint32_t bg = i == idx ? (idx == 2 ? 0xFF0000 : C_BLUE) : C_BTN_GRAY;
        lv_obj_set_style_bg_color(s_main_btn[i], lv_color_hex(bg), 0);
        lv_obj_t *lbl = lv_obj_get_child(s_main_btn[i], 0);
        if (lbl) {
            lv_obj_set_style_text_color(lbl, lv_color_hex(i == idx ? C_WHITE : C_GRAY_TXT), 0);
        }
    }
}

/* 点击按钮：切高亮 + 把控制字写给 Modbus 主站读 */
static void main_btn_event_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    ESP_LOGI(TAG, "主界面按钮点击 idx=%d", idx);
    main_btn_highlight(idx);

    uint16_t bits = (uint16_t)(1u << idx);      /* bit0 启动 / bit1 同步 / bit2 停止 */
    bsp_rs485_reg_set(4, bits);
    bsp_rs485_reg_set(5, (idx == 0) ? 1 : 0);   /* 状态位：只有「启动」算运行 */
    s_last_ctrl = bits;
}

static void set_label_if_changed(lv_obj_t *label, const char *text)
{
    const char *current = lv_label_get_text(label);
    if (!current || strcmp(current, text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void refresh_display(void)
{
    uint8_t addr = bsp_rs485_get_slave_addr();
    uint16_t raw0, raw1;
    bsp_rs485_get_display_values(&raw0, &raw1);
    int32_t first = raw0 < 0x8000 ? (int32_t)raw0 : (int32_t)raw0 - 0x10000;
    int32_t second = raw1 < 0x8000 ? (int32_t)raw1 : (int32_t)raw1 - 0x10000;
    bool thruster = addr == 4 || addr == 5;
    bool azimuth = addr == 6 || addr == 8;
    set_label_if_changed(s_data_name[0], thruster ? "侧推前" : azimuth ? "方向" : "未设置");
    set_label_if_changed(s_data_name[1], thruster ? "侧推后" : azimuth ? "档位" : "--");

    char text[24];
    if (thruster && first >= -100 && first <= 100) {
        snprintf(text, sizeof(text), "%ld%%", (long)first);
    } else if (azimuth && raw0 <= 359) {
        snprintf(text, sizeof(text), "%u°", (unsigned)raw0);
    } else {
        snprintf(text, sizeof(text), "--");
    }
    set_label_if_changed(s_data_value[0], text);
    if ((thruster || azimuth) && second >= -100 && second <= 100) {
        snprintf(text, sizeof(text), "%ld%%", (long)second);
    } else {
        snprintf(text, sizeof(text), "--");
    }
    set_label_if_changed(s_data_value[1], text);
}

/* 主站写寄存器之后，200 ms 内反映到界面 */
static void rs485_poll_cb(lv_timer_t *t)
{
    (void)t;
    refresh_display();
    uint16_t bits = (uint16_t)(bsp_rs485_reg_get(4) & 0x0007);
    if (bits == s_last_ctrl) {
        return;
    }
    s_last_ctrl = bits;

    int idx = (bits & 0x0001) ? 0 : (bits & 0x0002) ? 1 : (bits & 0x0004) ? 2 : -1;
    main_btn_highlight(idx);
    if (idx >= 0) {
        ESP_LOGI(TAG, "Modbus 写控制字 0x%04X -> 按钮 %d", (unsigned)bits, idx);
    }
}

static void create_main_screen(void)
{
    s_scr_main = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_scr_main);
    lv_obj_set_style_bg_color(s_scr_main, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_scr_main, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_scr_main, LV_OBJ_FLAG_SCROLLABLE);

    /* 长按热区先建，排在按钮下面：点按钮命中按钮，点空白才归它，
     * 所以「长按屏幕中央 5 秒」不会被按钮抢走。 */
    lv_obj_t *zone = lv_obj_create(s_scr_main);
    lv_obj_remove_style_all(zone);
    lv_obj_set_size(zone, APP_UI_H_RES, APP_UI_V_RES);
    lv_obj_set_pos(zone, 0, 0);
    lv_obj_add_flag(zone, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(zone, press_zone_event_cb, LV_EVENT_ALL, NULL);

    /* 左侧两行名称和数据由已保存角色决定。 */
    for (int i = 0; i < 2; i++) {
        lv_obj_t *box = lv_obj_create(s_scr_main);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, 92, 36);
        lv_obj_set_pos(box, 8, 36 + i * 61);
        lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
        lv_obj_set_style_radius(box, 3, 0);
        lv_obj_set_style_border_width(box, 2, 0);
        lv_obj_set_style_border_color(box, lv_color_hex(C_CYAN), 0);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);

        s_data_name[i] = label_new(box, "--", &lv_font_zh_roles20, C_WHITE);
        lv_obj_center(s_data_name[i]);
        s_data_value[i] = label_new(s_scr_main, "--", &lv_font_zh_roles20, C_CYAN);
        lv_obj_set_pos(s_data_value[i], 108, 42 + i * 61);
    }

    /* 三个大按钮：启动(蓝) / 同步 / 停止 */
    static const struct { int32_t x, w; const char *txt; } k_btn[3] = {
        { 202, 112, "启动" },
        { 349, 115, "同步" },
        { 496, 115, "停止" },
    };
    for (int i = 0; i < 3; i++) {
        uint32_t bg = (i == 0) ? C_BLUE : C_BTN_GRAY;
        uint32_t fg = (i == 0) ? C_WHITE : C_GRAY_TXT;
        lv_obj_t *b = btn_new(s_scr_main, k_btn[i].x, MAIN_BTN_Y, k_btn[i].w, MAIN_BTN_H,
                              k_btn[i].txt, &lv_font_zh24, bg, fg);
        lv_obj_set_style_radius(b, 20, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(C_BTN_GRAY_BRD), 0);
        lv_obj_add_event_cb(b, main_btn_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_main_btn[i] = b;
    }

    refresh_display();
    /* 轮询 Modbus 控制字，实现主站 → 界面的反向同步 */
    if (!lv_timer_create(rs485_poll_cb, 200, NULL)) {
        ESP_LOGE(TAG, "无法启动 RS485 界面刷新定时器");
    }

    lv_screen_load(s_scr_main);
}

/* =====================================================================
 * 密码弹窗
 * ===================================================================== */
static void dialog_close(void)
{
    if (s_overlay) {
        lv_obj_delete_async(s_overlay);
        s_overlay = NULL;
    }
    s_ta        = NULL;
    s_dlg_title = NULL;
}

/* 密码校验：键盘 OK 键与左侧「确定」按钮共用同一段逻辑。
 * 单独做按钮的原因：密码 hjh123 含数字，切到数字键盘后 LVGL 没有 OK 键，
 * 只能用固定按钮确认。 */
static void dialog_confirm(void)
{
    if (!s_overlay || !s_ta) {
        return;
    }
    const char *txt = lv_textarea_get_text(s_ta);
    if (strcmp(txt, APP_SETTINGS_PASSWORD) == 0) {
        dialog_close();
        lv_screen_load(s_scr_set);
    } else {
        lv_label_set_text(s_dlg_title, "密码错误");
        lv_obj_set_style_text_color(s_dlg_title, lv_color_hex(C_RED), 0);
        lv_textarea_set_text(s_ta, "");
    }
}

static void dialog_confirm_cb(lv_event_t *e)
{
    (void)e;
    dialog_confirm();
}

static void dialog_back_cb(lv_event_t *e)
{
    (void)e;
    dialog_close();
}

/* ---------------------------------------------------------------------
 * 自定义键盘：10 列 x 4 行，共 40 个真实按钮
 *
 * 为什么不用 lv_keyboard：
 *   它的按钮矩阵在本工程上没能按 10 列均分 —— 宽度设 336 和 400 时都只排
 *   出 7 列，数字 8/9/0 被挤到屏幕外。改用固定格子后，位置和大小全部由
 *   算式决定，做出来和预览图完全一致。
 *
 * 密码 hjh123 同时含字母和数字，所以把 a~z、0~9 排进一屏。
 * 占位符 "<" 表示退格。
 * ------------------------------------------------------------------- */
static const char *s_kb_rows[4][10] = {
    { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p" },
    { "a", "s", "d", "f", "g", "h", "j", "k", "l", "←" },
    { "z", "x", "c", "v", "b", "n", "m", ".", "-", "_" },
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0" },
};

static void kb_key_cb(lv_event_t *e)
{
    if (!s_ta) {
        return;
    }
    const char *txt = (const char *)lv_event_get_user_data(e);
    if (txt == NULL) {
        return;
    }
    if (strcmp(txt, "←") == 0) {
        lv_textarea_delete_char(s_ta);          /* 退格 */
    } else {
        lv_textarea_add_text(s_ta, txt);
    }
}

static void dialog_open(void)
{
    if (s_overlay) {
        dialog_close();
    }

    s_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_overlay);
    lv_obj_set_size(s_overlay, APP_UI_H_RES, APP_UI_V_RES);
    lv_obj_set_pos(s_overlay, 0, 0);
    lv_obj_set_style_bg_color(s_overlay, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_80, 0);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);   /* 挡住下面的点击 */
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_SCROLLABLE);

    /* 左半屏（0~240）：标题 + 输入框 + 返回 */
    s_dlg_title = label_new(s_overlay, "输入密码", &lv_font_zh20, C_WHITE);
    lv_obj_set_pos(s_dlg_title, 12, 8);

    s_ta = lv_textarea_create(s_overlay);
    lv_obj_set_size(s_ta, 216, 40);
    lv_obj_set_pos(s_ta, 12, 42);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_password_mode(s_ta, false);   /* 明文显示，方便核对 */
    lv_textarea_set_password_bullet(s_ta, "*");
    lv_obj_set_style_text_font(s_ta, &lv_font_zh20, 0);
    lv_obj_set_style_text_color(s_ta, lv_color_hex(C_WHITE), 0);
    lv_obj_set_style_border_color(s_ta, lv_color_hex(C_CARD_BRD), 0);
    lv_obj_set_style_radius(s_ta, 8, 0);

    lv_obj_t *back = btn_new(s_overlay, 12, 100, 88, 36, "返回", &lv_font_zh16, C_BTN_GRAY, C_GRAY_TXT);
    lv_obj_add_event_cb(back, dialog_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *ok = btn_new(s_overlay, 108, 100, 88, 36, "确定", &lv_font_zh16, C_BLUE, C_WHITE);
    lv_obj_add_event_cb(ok, dialog_confirm_cb, LV_EVENT_CLICKED, NULL);

    /* 右侧（240~640）：10 列 x 4 行固定格子
     * cell_w = (400 - 2*2 - 2*9) / 10 = 37
     * cell_h = (172 - 2*2 - 2*3) / 4  = 40
     * 共占 392 x 170，完整落在屏幕内。 */
    const int kb_x   = 240;
    const int kb_w   = 400;
    const int kb_pad = 2;
    const int kb_gap = 2;
    const int cell_w = (kb_w - kb_pad * 2 - kb_gap * 9) / 10;
    const int cell_h = (APP_UI_V_RES - kb_pad * 2 - kb_gap * 3) / 4;

    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 10; c++) {
            lv_obj_t *key = lv_button_create(s_overlay);
            lv_obj_set_size(key, cell_w, cell_h);
            lv_obj_set_pos(key, kb_x + kb_pad + c * (cell_w + kb_gap),
                           kb_pad + r * (cell_h + kb_gap));
            lv_obj_set_style_radius(key, 3, 0);
            lv_obj_set_style_bg_color(key, lv_color_hex(0x2A3139), 0);
            lv_obj_set_style_bg_opa(key, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(key, 0, 0);
            lv_obj_set_style_shadow_width(key, 0, 0);
            lv_obj_set_style_pad_all(key, 0, 0);
            lv_obj_remove_flag(key, LV_OBJ_FLAG_SCROLLABLE);

            lv_obj_t *lbl = label_new(key, s_kb_rows[r][c], &lv_font_zh20, C_WHITE);
            lv_obj_center(lbl);
            lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);

            lv_obj_add_event_cb(key, kb_key_cb, LV_EVENT_CLICKED,
                                (void *)s_kb_rows[r][c]);
        }
    }
}

/* =====================================================================
 * 设置界面
 * ===================================================================== */
static void settings_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_scr_main);
}

static void version_check_cb(lv_event_t *e)
{
    (void)e;
    lv_label_set_text(s_ver_status, "未连接网络");
    lv_obj_set_style_text_color(s_ver_status, lv_color_hex(C_RED), 0);
}

static void role_select_cb(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    s_pending_addr = k_roles[index].addr;

    for (int i = 0; i < 4; i++) {
        lv_obj_set_style_bg_color(s_role_btn[i],
                                  lv_color_hex(i == index ? C_BLUE : C_BTN_GRAY), 0);
    }
    lv_label_set_text_fmt(s_addr_value, "%u", (unsigned)s_pending_addr);
    lv_label_set_text(s_addr_status, "未保存");
    lv_obj_set_style_text_color(s_addr_status, lv_color_hex(C_RED), 0);
}

static void addr_save_cb(lv_event_t *e)
{
    (void)e;
    uint8_t previous = bsp_rs485_get_slave_addr();
    esp_err_t err = bsp_rs485_set_slave_addr(s_pending_addr);
    if (err == ESP_OK) {
        if (previous != s_pending_addr) {
            s_last_ctrl = 0;
            main_btn_highlight(-1);
        }
        refresh_display();
        lv_label_set_text(s_addr_status, "已保存");
        lv_obj_set_style_text_color(s_addr_status, lv_color_hex(C_GREEN), 0);
    } else {
        ESP_LOGE(TAG, "保存角色地址失败: %d", (int)err);
        lv_label_set_text(s_addr_status, "保存失败");
        lv_obj_set_style_text_color(s_addr_status, lv_color_hex(C_RED), 0);
    }
}

static void create_settings_screen(void)
{
    s_scr_set = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_scr_set);
    lv_obj_set_style_bg_color(s_scr_set, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_scr_set, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_scr_set, LV_OBJ_FLAG_SCROLLABLE);

    /* 顶栏：返回 + 标题 */
    lv_obj_t *back = btn_new(s_scr_set, 8, 6, 64, 28, "返回", &lv_font_zh16, C_BTN_GRAY, C_GRAY_TXT);
    lv_obj_add_event_cb(back, settings_back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = label_new(s_scr_set, "设置", &lv_font_zh20, C_WHITE);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

    /* ---------- 卡片 1：固件版本（300x122） ---------- */
    lv_obj_t *c1 = card_new(s_scr_set, 16, 42, 300, 122);

    lv_obj_t *t1 = label_new(c1, "固件版本", &lv_font_zh24, C_WHITE);
    lv_obj_set_pos(t1, 12, 8);

    lv_obj_t *ver = label_new(c1, APP_FW_VERSION, &lv_font_zh20, C_DIM2);
    lv_obj_set_pos(ver, 12, 42);

    lv_obj_t *chk = btn_new(c1, 12, 72, 120, 32, "检查更新", &lv_font_zh20, C_BTN_GRAY, C_WHITE);
    lv_obj_add_event_cb(chk, version_check_cb, LV_EVENT_CLICKED, NULL);

    s_ver_status = label_new(c1, "未检查", &lv_font_zh20, C_DIM2);
    lv_obj_set_pos(s_ver_status, 144, 78);

    /* ---------- 卡片 2：485 从站地址（300x122） ---------- */
    lv_obj_t *c2 = card_new(s_scr_set, 324, 42, 300, 122);

    lv_obj_t *t2 = label_new(c2, "485 从站地址", &lv_font_zh24, C_WHITE);
    lv_obj_set_pos(t2, 12, 8);

    s_pending_addr = bsp_rs485_get_slave_addr();
    for (int i = 0; i < 4; i++) {
        lv_obj_t *b = btn_new(c2, 10 + i * 70, 44, 68, 30, k_roles[i].name,
                              &lv_font_zh16,
                              k_roles[i].addr == s_pending_addr ? C_BLUE : C_BTN_GRAY, C_WHITE);
        lv_obj_set_style_radius(b, 5, 0);
        lv_obj_add_event_cb(b, role_select_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_role_btn[i] = b;
    }

    s_addr_value = label_new(c2, "", &lv_font_zh24, C_BLUE);
    lv_label_set_text_fmt(s_addr_value, "%u", (unsigned)s_pending_addr);
    lv_obj_align(s_addr_value, LV_ALIGN_TOP_RIGHT, -12, 8);

    lv_obj_t *save = btn_new(c2, 12, 80, 90, 30, "保存", &lv_font_zh20, C_BTN_GRAY, C_WHITE);
    lv_obj_add_event_cb(save, addr_save_cb, LV_EVENT_CLICKED, NULL);

    s_addr_status = label_new(c2, "", &lv_font_zh20, C_GREEN);
    lv_obj_set_pos(s_addr_status, 112, 86);
}

/* =====================================================================
 * 初始化
 * ===================================================================== */
static void splash_done_cb(lv_timer_t *timer)
{
    lv_obj_t *splash = lv_timer_get_user_data(timer);
    lv_screen_load(s_scr_main);
    lv_obj_delete_async(splash);
}

void app_ui_init(void)
{
    create_main_screen();
    create_settings_screen();

    lv_timer_create(press_timer_cb, 100, NULL);

    lv_obj_t *splash = lv_obj_create(NULL);
    lv_obj_remove_style_all(splash);
    lv_obj_set_style_bg_color(splash, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(splash, LV_OPA_COVER, 0);
    lv_obj_t *image = lv_image_create(splash);
    lv_image_set_src(image, &hjh_splash);
    lv_obj_center(image);
    lv_screen_load(splash);
    lv_timer_t *timer = lv_timer_create(splash_done_cb, 3000, splash);
    if (timer) {
        lv_timer_set_repeat_count(timer, 1);
    } else {
        ESP_LOGE(TAG, "无法启动开机画面定时器");
        lv_screen_load(s_scr_main);
        lv_obj_delete_async(splash);
    }

    ESP_LOGI(TAG, "界面就绪：主界面 %dx%d，长按中央 %d ms 进入设置",
             APP_UI_H_RES, APP_UI_V_RES, APP_LONGPRESS_MS);
}

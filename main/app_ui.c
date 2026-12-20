/**
 * @file    app_ui.c
 * @brief   640x172 横屏界面：主界面 + 长按密码 + 设置界面
 *
 * 主界面严格按 3.49.png 的像素坐标与色值还原（见下方 MAIN_* 常量）。
 * 长按屏幕中央空白处 5 秒 → 密码框（hjh123）→ 设置界面。
 * 设置界面照搬参考工程的三张卡片（固件版本 / 485 从站地址 / WiFi），
 * 小屏放不下纵向排布，改成横排三卡；功能只做静态显示。
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "app_ui.h"
#include "user_config.h"

LV_FONT_DECLARE(lv_font_zh16);
LV_FONT_DECLARE(lv_font_zh20);
LV_FONT_DECLARE(lv_font_zh24);

static const char *TAG = "app_ui";

/* ---------------- 配色（取自 3.49.png 实测像素） ---------------- */
#define C_BG          0x14191E     /* 主界面整体底色 */
#define C_BTN_GRAY    0x21272E     /* 同步 / 停止 底色 */
#define C_BTN_GRAY_BRD 0x2D353C    /* 灰按钮 1px 描边 */
#define C_BLUE        0x0884F8     /* 启动 底色 */
#define C_WHITE       0xFFFFFF
#define C_MAIN_TXT    0xD6D6D7     /* 「前」/「后」字色 */
#define C_GRAY_TXT    0xB8C2CC     /* 灰按钮文字 */
#define C_BOX_BRD     0x8B836C     /* 左四 / 右三 描边框 */

#define C_CARD        0x15181C     /* 设置卡片底 */
#define C_CARD_BRD    0x252A30
#define C_DIM         0x5F666E
#define C_DIM2        0x8A929B
#define C_GREEN       0x35D07F
#define C_RED         0xEF4444

/* ---------------- 主界面几何（3.49.png 实测） ---------------- */
#define MAIN_BTN_Y    30
#define MAIN_BTN_H    112

static lv_obj_t *s_scr_main;
static lv_obj_t *s_scr_set;
static lv_obj_t *s_main_btn[3];      /* 启动 / 同步 / 停止 */

static lv_obj_t *s_overlay;          /* 密码弹窗 */
static lv_obj_t *s_dlg_title;
static lv_obj_t *s_ta;

static uint32_t s_press_tick;
static bool     s_pressing;

/* 设置页里需要动态改写的状态文字 */
static lv_obj_t *s_ver_status;
static lv_obj_t *s_addr_value;
static lv_obj_t *s_addr_status;
static lv_obj_t *s_wifi_state;
static lv_obj_t *s_scan_hint;
static uint8_t   s_pending_addr = 1;
static lv_obj_t *s_digit_btn[10];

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
    if (lv_tick_elaps(s_press_tick) >= APP_LONGPRESS_MS) {
        s_pressing = false;
        if (lv_screen_active() == s_scr_main) {
            dialog_open();
        }
    }
}

static void press_zone_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        s_press_tick = lv_tick_get();
        s_pressing   = true;
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_pressing = false;
    }
}

/* 启动/同步/停止：只做高亮反馈，功能未接 */
static void main_btn_event_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    ESP_LOGI(TAG, "主界面按钮点击 idx=%d", idx);
    for (int i = 0; i < 3; i++) {
        lv_obj_set_style_bg_color(s_main_btn[i], lv_color_hex(i == idx ? C_BLUE : C_BTN_GRAY), 0);
        lv_obj_t *lbl = lv_obj_get_child(s_main_btn[i], 0);
        if (lbl) {
            lv_obj_set_style_text_color(lbl, lv_color_hex(i == idx ? C_WHITE : C_GRAY_TXT), 0);
        }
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

    /* 左侧「前」「后」标签 */
    lv_obj_t *l_front = label_new(s_scr_main, "前", &lv_font_zh20, C_MAIN_TXT);
    lv_obj_set_pos(l_front, 30, 41);
    lv_obj_t *l_back = label_new(s_scr_main, "后", &lv_font_zh20, C_MAIN_TXT);
    lv_obj_set_pos(l_back, 30, 102);

    /* 描边小框「左四」「右三」（只显示不可点） */
    for (int i = 0; i < 2; i++) {
        lv_obj_t *box = lv_obj_create(s_scr_main);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, 93, 36);
        lv_obj_set_pos(box, 58, 36 + i * 61);
        lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
        lv_obj_set_style_radius(box, 3, 0);
        lv_obj_set_style_border_width(box, 2, 0);
        lv_obj_set_style_border_color(box, lv_color_hex(C_BOX_BRD), 0);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *t = label_new(box, i == 0 ? "左四" : "右三", &lv_font_zh20, C_WHITE);
        lv_obj_center(t);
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

static void dialog_keyboard_cb(lv_event_t *e)
{
    if (!s_overlay) {
        return;
    }
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_CANCEL) {
        dialog_close();
        return;
    }
    if (code != LV_EVENT_READY) {
        return;
    }

    const char *txt = s_ta ? lv_textarea_get_text(s_ta) : "";
    if (strcmp(txt, APP_SETTINGS_PASSWORD) == 0) {
        dialog_close();
        lv_screen_load(s_scr_set);
    } else {
        lv_label_set_text(s_dlg_title, "密码错误");
        lv_obj_set_style_text_color(s_dlg_title, lv_color_hex(C_RED), 0);
        lv_textarea_set_text(s_ta, "");
    }
}

static void dialog_back_cb(lv_event_t *e)
{
    (void)e;
    dialog_close();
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

    s_dlg_title = label_new(s_overlay, "输入密码", &lv_font_zh20, C_WHITE);
    lv_obj_set_pos(s_dlg_title, 14, 10);

    s_ta = lv_textarea_create(s_overlay);
    lv_obj_set_size(s_ta, 200, 38);
    lv_obj_set_pos(s_ta, 112, 4);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_password_mode(s_ta, true);
    lv_textarea_set_password_bullet(s_ta, "*");
    lv_obj_set_style_text_font(s_ta, &lv_font_zh20, 0);
    lv_obj_set_style_text_color(s_ta, lv_color_hex(C_WHITE), 0);
    lv_obj_set_style_border_color(s_ta, lv_color_hex(C_CARD_BRD), 0);
    lv_obj_set_style_radius(s_ta, 8, 0);

    lv_obj_t *back = btn_new(s_overlay, 560, 4, 64, 30, "返回", &lv_font_zh16, C_BTN_GRAY, C_GRAY_TXT);
    lv_obj_add_event_cb(back, dialog_back_cb, LV_EVENT_CLICKED, NULL);

    /* 640x172 屏放不下标准 470x190 键盘，压缩到 624x118（4 行 x ~29px） */
    lv_obj_t *kb = lv_keyboard_create(s_overlay);
    lv_obj_set_size(kb, 624, 118);
    lv_obj_set_pos(kb, 8, 48);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_keyboard_set_textarea(kb, s_ta);
    lv_obj_add_event_cb(kb, dialog_keyboard_cb, LV_EVENT_ALL, NULL);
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

static void digit_cb(lv_event_t *e)
{
    int d = (int)(intptr_t)lv_event_get_user_data(e);
    s_pending_addr = (uint8_t)d;

    for (int i = 1; i <= 9; i++) {
        if (s_digit_btn[i]) {
            lv_obj_set_style_bg_color(s_digit_btn[i], lv_color_hex(i == d ? C_BLUE : C_BTN_GRAY), 0);
        }
    }
    lv_label_set_text_fmt(s_addr_value, "%d", d);
    lv_label_set_text(s_addr_status, "");
}

static void addr_save_cb(lv_event_t *e)
{
    (void)e;
    /* 本工程未接 Modbus，只做界面反馈 */
    lv_label_set_text(s_addr_status, "已保存");
    lv_obj_set_style_text_color(s_addr_status, lv_color_hex(C_GREEN), 0);
}

static void scan_cb(lv_event_t *e)
{
    (void)e;
    lv_label_set_text(s_scan_hint, "未发现网络");
}

static void wifi_disc_cb(lv_event_t *e)
{
    (void)e;
    lv_label_set_text(s_wifi_state, "未连接");
    lv_obj_set_style_text_color(s_wifi_state, lv_color_hex(C_DIM), 0);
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

    /* ---------- 卡片 1：固件版本 ---------- */
    lv_obj_t *c1 = card_new(s_scr_set, 8, 42, 200, 122);

    lv_obj_t *t1 = label_new(c1, "固件版本", &lv_font_zh16, C_DIM);
    lv_obj_set_pos(t1, 10, 8);

    lv_obj_t *ver = label_new(c1, APP_FW_VERSION, &lv_font_zh20, C_WHITE);
    lv_obj_set_pos(ver, 10, 28);

    lv_obj_t *chk = btn_new(c1, 10, 56, 88, 26, "检查更新", &lv_font_zh16, C_BTN_GRAY, C_GRAY_TXT);
    lv_obj_add_event_cb(chk, version_check_cb, LV_EVENT_CLICKED, NULL);

    s_ver_status = label_new(c1, "未检查", &lv_font_zh16, C_DIM);
    lv_obj_set_pos(s_ver_status, 10, 90);

    /* ---------- 卡片 2：485 从站地址 ---------- */
    lv_obj_t *c2 = card_new(s_scr_set, 220, 42, 200, 122);

    lv_obj_t *t2 = label_new(c2, "485 从站地址", &lv_font_zh16, C_DIM);
    lv_obj_set_pos(t2, 10, 6);

    for (int d = 1; d <= 9; d++) {
        lv_obj_t *b = btn_new(c2, 10 + (d - 1) * 18, 24, 16, 22, "",
                              &lv_font_zh16,
                              d == s_pending_addr ? C_BLUE : C_BTN_GRAY,
                              C_WHITE);
        lv_obj_set_style_radius(b, 5, 0);
        lv_obj_t *lbl = lv_obj_get_child(b, 0);
        if (lbl) {
            lv_label_set_text_fmt(lbl, "%d", d);
        }
        lv_obj_add_event_cb(b, digit_cb, LV_EVENT_CLICKED, (void *)(intptr_t)d);
        s_digit_btn[d] = b;
    }

    s_addr_value = label_new(c2, "1", &lv_font_zh20, C_BLUE);
    lv_obj_align(s_addr_value, LV_ALIGN_TOP_RIGHT, -10, 24);

    lv_obj_t *save = btn_new(c2, 10, 54, 58, 24, "保存", &lv_font_zh16, C_BTN_GRAY, C_GRAY_TXT);
    lv_obj_add_event_cb(save, addr_save_cb, LV_EVENT_CLICKED, NULL);

    s_addr_status = label_new(c2, "", &lv_font_zh16, C_GREEN);
    lv_obj_set_pos(s_addr_status, 76, 58);

    /* ---------- 卡片 3：WiFi ---------- */
    lv_obj_t *c3 = card_new(s_scr_set, 432, 42, 200, 122);

    lv_obj_t *t3 = label_new(c3, "WiFi", &lv_font_zh20, C_WHITE);
    lv_obj_set_pos(t3, 10, 6);

    s_wifi_state = label_new(c3, "未连接", &lv_font_zh16, C_DIM);
    lv_obj_set_pos(s_wifi_state, 10, 32);

    lv_obj_t *scan = btn_new(c3, 10, 56, 88, 26, "扫描网络", &lv_font_zh16, C_BTN_GRAY, C_GRAY_TXT);
    lv_obj_add_event_cb(scan, scan_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *disc = btn_new(c3, 106, 56, 54, 26, "断开", &lv_font_zh16, C_BTN_GRAY, C_GRAY_TXT);
    lv_obj_add_event_cb(disc, wifi_disc_cb, LV_EVENT_CLICKED, NULL);

    s_scan_hint = label_new(c3, "", &lv_font_zh16, C_DIM);
    lv_obj_set_pos(s_scan_hint, 10, 90);
}

/* =====================================================================
 * 初始化
 * ===================================================================== */
void app_ui_init(void)
{
    create_main_screen();
    create_settings_screen();

    lv_timer_create(press_timer_cb, 100, NULL);

    ESP_LOGI(TAG, "界面就绪：主界面 %dx%d，长按中央 %d ms 进入设置",
             APP_UI_H_RES, APP_UI_V_RES, APP_LONGPRESS_MS);
}

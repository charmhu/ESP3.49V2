#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LCD349_DESKTOP 1
#include "../main/app_ui.c"

static uint16_t regs[16] = {[4] = 1, [5] = 1};
static uint8_t address = 1;
static bool save_fails;
static uint32_t tick;

uint16_t bsp_rs485_reg_get(uint16_t idx) { return regs[idx]; }
void bsp_rs485_reg_set(uint16_t idx, uint16_t val) { regs[idx] = val; }
uint8_t bsp_rs485_get_slave_addr(void) { return address; }
void bsp_rs485_get_display_values(uint16_t *value0, uint16_t *value1)
{
    *value0 = regs[0];
    *value1 = regs[1];
}
esp_err_t bsp_rs485_set_slave_addr(uint8_t addr)
{
    if (save_fails || (addr != 4 && addr != 5 && addr != 6 && addr != 8)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (address != addr) {
        regs[0] = regs[1] = regs[4] = regs[5] = 0;
        address = addr;
    }
    return ESP_OK;
}

static uint32_t ticks(void) { return tick; }
static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_display_flush_ready(display);
}

int main(void)
{
    static uint16_t buffer[640 * 20];
    lv_init();
    lv_tick_set_cb(ticks);
    lv_display_t *display = lv_display_create(640, 172);
    assert(display);
    lv_display_set_buffers(display, buffer, NULL, sizeof(buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    app_ui_init();

    assert(lv_screen_active() != s_scr_main);
    tick = 2999;
    lv_timer_handler();
    assert(lv_screen_active() != s_scr_main);
    tick = 3000;
    lv_timer_handler();
    assert(lv_screen_active() == s_scr_main);
    assert(strcmp(lv_label_get_text(s_data_name[0]), "未设置") == 0);

    for (int i = 0; i < 4; i++) {
        uint8_t previous = address;
        lv_obj_send_event(s_role_btn[i], LV_EVENT_CLICKED, NULL);
        assert(address == previous && s_pending_addr == k_roles[i].addr);
        if (i == 0) {
            save_fails = true;
            addr_save_cb(NULL);
            assert(address == previous && strcmp(lv_label_get_text(s_addr_status), "保存失败") == 0);
            save_fails = false;
        }
        addr_save_cb(NULL);
        assert(address == k_roles[i].addr);
        assert(regs[0] == 0 && regs[1] == 0 && regs[4] == 0 && regs[5] == 0);
        if (i < 2) {
            regs[0] = 80;
            regs[1] = (uint16_t)-80;
            refresh_display();
            assert(strcmp(lv_label_get_text(s_data_name[0]), "侧推前") == 0);
            assert(strcmp(lv_label_get_text(s_data_name[1]), "侧推后") == 0);
            assert(strcmp(lv_label_get_text(s_data_value[0]), "80%") == 0);
            assert(strcmp(lv_label_get_text(s_data_value[1]), "-80%") == 0);
            regs[0] = 100;
            regs[1] = (uint16_t)-100;
            refresh_display();
            assert(strcmp(lv_label_get_text(s_data_value[0]), "100%") == 0);
            assert(strcmp(lv_label_get_text(s_data_value[1]), "-100%") == 0);
            lv_obj_update_layout(s_scr_main);
            assert(lv_obj_get_x(s_data_value[1]) + lv_obj_get_width(s_data_value[1]) <=
                   lv_obj_get_x(s_main_btn[0]));
            regs[1] = (uint16_t)-101;
            refresh_display();
            assert(strcmp(lv_label_get_text(s_data_value[1]), "--") == 0);
        } else {
            regs[0] = 160;
            regs[1] = (uint16_t)-80;
            refresh_display();
            assert(strcmp(lv_label_get_text(s_data_name[0]), "方向") == 0);
            assert(strcmp(lv_label_get_text(s_data_name[1]), "档位") == 0);
            assert(strcmp(lv_label_get_text(s_data_value[0]), "160°") == 0);
            assert(strcmp(lv_label_get_text(s_data_value[1]), "-80%") == 0);
            regs[0] = 359;
            refresh_display();
            assert(strcmp(lv_label_get_text(s_data_value[0]), "359°") == 0);
            lv_obj_update_layout(s_scr_main);
            assert(lv_obj_get_x(s_data_value[0]) + lv_obj_get_width(s_data_value[0]) <=
                   lv_obj_get_x(s_main_btn[0]));
        }
    }
    regs[0] = 360;
    regs[1] = 101;
    refresh_display();
    assert(strcmp(lv_label_get_text(s_data_value[0]), "--") == 0);
    assert(strcmp(lv_label_get_text(s_data_value[1]), "--") == 0);
    lv_obj_send_event(s_main_btn[2], LV_EVENT_CLICKED, NULL);
    assert((lv_color_to_u32(lv_obj_get_style_bg_color(s_main_btn[2], LV_PART_MAIN)) & 0xFFFFFF) == 0xFF0000);
    assert(regs[4] == 4 && regs[5] == 0);
    regs[4] = 1;
    rs485_poll_cb(NULL);
    assert((lv_color_to_u32(lv_obj_get_style_bg_color(s_main_btn[2], LV_PART_MAIN)) & 0xFFFFFF) == C_BTN_GRAY);
    regs[4] = 4;
    rs485_poll_cb(NULL);
    assert((lv_color_to_u32(lv_obj_get_style_bg_color(s_main_btn[2], LV_PART_MAIN)) & 0xFFFFFF) == 0xFF0000);

    lv_obj_update_layout(s_scr_set);
    for (int i = 0; i < 4; i++) {
        assert(lv_obj_get_width(lv_obj_get_child(s_role_btn[i], 0)) <= 68);
    }
    lv_font_glyph_dsc_t glyph;
    assert(lv_font_get_glyph_dsc(&lv_font_zh_roles20, &glyph, 0x6863, 0));
    assert(lv_font_get_glyph_dsc(&lv_font_zh_roles20, &glyph, 0x00B0, 0));
    puts("3.49 UI host tests passed");
    return 0;
}

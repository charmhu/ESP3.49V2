/**
 * @file    app_ui.h
 * @brief   主界面 + 长按密码 + 设置界面
 */
#pragma once

#include "lvgl.h"

/** 建主界面与设置界面，并起长按检测定时器。调用前必须已 bsp_lcd_lvgl_lock()。 */
void app_ui_init(void);

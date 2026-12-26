/**
 * @file    user_config.h
 * @brief   ESP32-S3-LCD-3.49 自研驱动板 V2.0 —— 板级配置
 *
 * 屏：华夏彩光电 H0349S001T001，驱动 IC = AXS15231B，172x640，QSPI 4 线
 * 主控：ESP32-S3-WROOM-1 N16R8（16MB Flash + 8MB PSRAM）
 */
#pragma once

#ifndef LCD349_DESKTOP
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#endif

#define BSP_BOARD_NAME      "ESP32-S3-LCD-3.49 V2.0 (AXS15231B 172x640 QSPI)"

/* =====================================================================
 * 1. 屏参数
 * ---------------------------------------------------------------------
 * 面板原生 GRAM 按 172 列 x 640 行寻址，而玻璃是 640(横) x 172(竖) 的长条，
 * 所以原生写进去的画面是「躺着」的。要让界面正着显示，LVGL 侧转 90°：
 *   lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_90)
 * 旋转后 LVGL 的逻辑分辨率变成 640x172，flush_cb 收到的整帧缓冲也要再转
 * 90° 才能按 172 列 x 640 行推给面板（见 bsp_lcd.c 的 lvgl_flush_cb）。
 * ===================================================================== */
#define BSP_LCD_H_RES       172
#define BSP_LCD_V_RES       640
#define BSP_LCD_BPP         16

/* 诊断版：上电五色测试，UI 显示 15 秒后仅复位 LCD 一次。正常使用改为 0。
 *
 * ⚠ 必须为 0：
 *   1 = 上电先直接 DMA 刷 红/绿/蓝/白/黑 五个整屏画面（不经 LVGL），
 *       这就是「上电花屏」的真实来源；
 *   且 UI 起来 15 秒后会关背光、复位 LCD 并重新初始化，屏幕会再黑一下。
 *   排线接触已修好，诊断用途结束，恢复为正常显示。 */
#define BSP_LCD_DIAGNOSTICS 0

/* 1 = 横屏（逻辑 640x172）；0 = 竖屏（逻辑 172x640） */
#define BSP_LCD_ROTATE_90   1

/* 旋转实现方式：
 *   1 = 本工程自带「按源行顺序读」的快速旋转（访存少约 16 倍，快）
 *   0 = LVGL 自带的 lv_draw_sw_rotate（参考实现，慢但确定）
 * 图像不对时先切 0：若 0 正常、1 花屏 → 是快速旋转算错了；
 * 若两个都花屏 → 与旋转无关，查几何/字节序。 */
#define BSP_LCD_ROT_CUSTOM  1

/* ---------------------------------------------------------------------
 * 1.1 QSPI 数据线位序 —— 本板 V2.0 贴 R47+R48（出厂默认组）
 * ---------------------------------------------------------------------
 * ★ 实测定案（2026-12-08）：
 *   同一块屏插到微雪 ESP32-S3-Touch-LCD-3.49 V2 模块上点亮成功，其接法是
 *   27=D2(IO13) 28=D3(IO14) 29=D1(IO12) 30=D0(IO11)，即面板 QSPI 命令通道
 *   实际落在 FPC 第 30 脚，规格书表格里 29/30 的先后与实物不符。
 *
 * 本板对应配法：SWAP_D0_D1 = 1 →
 *   ESP data0 → IO12 → J1.30 = 面板命令通道   ✔
 *   ESP data1 → IO11 → J1.29
 *   ESP data2 → IO13 → J1.27
 *   ESP data3 → IO14 → J1.28
 * 若改贴 R52+R70，本宏要改回 0。
 * --------------------------------------------------------------------- */
#define BSP_LCD_SWAP_D0_D1  1
#define BSP_LCD_SWAP_D2_D3  0

/* QSPI 时钟。微雪板 40MHz；本板 0.3mm 节距 FPC + 手焊 ZIF 座，取 20MHz 稳。
 *
 * 曾临时降到 10MHz 排查花屏，结论是 FPC 排线座接触不良（触摸 0x3B 与显示数据
 * 同时随机失效即为此证据），接触修好后 20MHz 正常，故恢复。 */
#define BSP_LCD_PCLK_HZ     (20 * 1000 * 1000)

/* SPI 模式（CPOL/CPHA），组件与微雪例程都用 3 */
#define BSP_LCD_SPI_MODE    3

/* 初始化命令表：1 = 只发 0x11(Sleep Out) + 0x29(Display On)，与微雪一致 */
#define BSP_LCD_USE_MIN_INIT  1

/* RGB565 字节序：该屏 QSPI 写像素要求高字节先出，主机侧必须交换一次。
 * 症状：整屏红蓝互换 / 偏色 / 发灰 → 先把这里翻成 0 再试。 */
#define BSP_LCD_RGB565_SWAP 1

/* ---------------------------------------------------------------------
 * 1.2 DMA 分段
 * ---------------------------------------------------------------------
 * ⚠ 必须整宽写入、从第 0 行顺序往下：
 *   esp_lcd_axs15231b 的 draw_bitmap 在 QSPI 模式下**只发 CASET（列窗口）、
 *   不发 RASET（行窗口）**，行地址依赖面板内部指针顺序推进。
 *   所以 LVGL 必须用 LV_DISPLAY_RENDER_MODE_FULL。
 * 分段沿面板的 640 行方向切，每段 64 行 → 172 x 64 x 2 = 22016 B。
 * --------------------------------------------------------------------- */
#define BSP_LCD_DMA_CHUNK_LINES 64                                  /* 必须整除 BSP_LCD_V_RES */
#define BSP_LCD_FRAME_BYTES     (BSP_LCD_H_RES * BSP_LCD_V_RES * 2)  /* 220160 B */
#define BSP_LCD_CHUNK_BYTES     (BSP_LCD_H_RES * BSP_LCD_DMA_CHUNK_LINES * 2)

/* 单段传输等待上限。一段在 20MHz 下只要约 2.2ms，50ms 已经是 20 倍余量；
 * 原来设 200ms，一旦 SPI 卡住 10 段就是 2 秒，五帧下来正好凑成你看到的
 * 「卡 10 秒」，而且会让故障看起来像死机。 */
#define BSP_LCD_CHUNK_TIMEOUT_MS 50

/* =====================================================================
 * 2. 引脚（取自 V2.0 原理图 J1 / U1）
 * ===================================================================== */
#define BSP_LCD_HOST        SPI3_HOST

#define BSP_PIN_LCD_CS      GPIO_NUM_9
#define BSP_PIN_LCD_PCLK    GPIO_NUM_10
#define BSP_PIN_LCD_D0      GPIO_NUM_11
#define BSP_PIN_LCD_D1      GPIO_NUM_12
#define BSP_PIN_LCD_D2      GPIO_NUM_13
#define BSP_PIN_LCD_D3      GPIO_NUM_14
#define BSP_PIN_LCD_RST     GPIO_NUM_15      /* R30 10k 上拉，低有效 */
#define BSP_PIN_LCD_BL      GPIO_NUM_8       /* IO8 → AP3032 CTRL */
#define BSP_PIN_LCD_TE      GPIO_NUM_21      /* J1.45，R82 0Ω 已贴 → TE 可用 */

/* 1 = 每帧写入前等一次 TE 边沿，把写入起点对齐到面板的消隐期。
 * 注意：整帧 220160 B @20MHz 要 22 ms，比面板一帧 16.7 ms 还长，
 * 所以 TE 只能把撕裂线位置「固定下来」，不能完全消除；要根治得靠局部刷新或提高时钟。 */
#define BSP_LCD_TE_SYNC     1

/* 实际送进 spi_bus_config_t 的 data0~data3，由位序开关决定怎么取 */
#if BSP_LCD_SWAP_D0_D1
  #define BSP_LCD_DATA0_PIN  BSP_PIN_LCD_D1   /* IO12 → J1.30 = 面板 bit0 */
  #define BSP_LCD_DATA1_PIN  BSP_PIN_LCD_D0   /* IO11 → J1.29 = 面板 bit1 */
#else
  #define BSP_LCD_DATA0_PIN  BSP_PIN_LCD_D0
  #define BSP_LCD_DATA1_PIN  BSP_PIN_LCD_D1
#endif

#if BSP_LCD_SWAP_D2_D3
  #define BSP_LCD_DATA2_PIN  BSP_PIN_LCD_D3
  #define BSP_LCD_DATA3_PIN  BSP_PIN_LCD_D2
#else
  #define BSP_LCD_DATA2_PIN  BSP_PIN_LCD_D2
  #define BSP_LCD_DATA3_PIN  BSP_PIN_LCD_D3
#endif

/* =====================================================================
 * 3. 背光（IO8 → AP3032 CTRL，单路 PWM）
 * ---------------------------------------------------------------------
 * AP3032 手册：CTRL PWM > 25 kHz 进直通调光，没有可闻噪声。取 25 kHz / 10 bit。
 * 板上 R13 100k 把 CTRL 下拉到地，GPIO 未配置时背光是灭的（上电不白屏闪）。
 * ===================================================================== */
#define BSP_BL_PWM_HZ       25000
#define BSP_BL_PWM_BITS     10
#define BSP_BL_PWM_RES      LEDC_TIMER_10_BIT
#define BSP_BL_LEDC_TIMER   LEDC_TIMER_1
#define BSP_BL_LEDC_CH      LEDC_CHANNEL_1
#define BSP_BL_MAX_PERCENT  60      /* 亮度上限（%），可改到 100 */

/* =====================================================================
 * 4. I²C
 * ---------------------------------------------------------------------
 * ⚠ ESP32-S3 的 I2C0 默认引脚是 IO8/IO9，本板 IO8 是背光、IO9 是 LCD_CS，
 *   必须显式指定 18/17，否则一开 I²C 就把背光和片选抢走。
 * ===================================================================== */
#define BSP_I2C_PORT        I2C_NUM_0
#define BSP_PIN_I2C_SCL     GPIO_NUM_18
#define BSP_PIN_I2C_SDA     GPIO_NUM_17
#define BSP_PIN_TP_INT      GPIO_NUM_16
#define BSP_I2C_HZ          (400 * 1000)

#define BSP_TP_ADDR         0x3B    /* AXS15231B 内置触摸 */
#define BSP_EXP_ADDR        0x70    /* TCA9538 拨码扩展器 */

/* =====================================================================
 * 5. 触摸映射
 * ---------------------------------------------------------------------
 * 触摸 IC 上报的是面板原生坐标（rx 沿长边、ry 沿短边）。
 * 这里只负责把原始坐标换到「面板 GRAM 坐标系」= 竖屏 172x640；
 * 横屏那 90° 由 LVGL 的 lv_display_rotate_point() 自动做，
 * ⚠ 千万别在这里再转一次，否则会转两遍。
 *
 * 方向反了只改下面三个开关，不要动逻辑。
 * ===================================================================== */
/* ---------------------------------------------------------------------
 * 5.1 触摸总开关
 * ---------------------------------------------------------------------
 * 1 = 正常初始化触摸
 * 0 = 完全不初始化触摸：不建 I²C 设备、不做读法探测、不注册 LVGL 输入设备。
 *
 * 曾因花屏把这里设为 0：当时 0x3B 能 ACK 但 4 种读法全被 NACK，误判为 IC 不接受
 * 命令。最终确认是 FPC 排线座接触不良，接触修好后触摸恢复，故重新打开。
 *
 * 若日后触摸又出现「地址 ACK、读数据 NACK」，优先查排线与 ZIF 座。
 * -------------------------------------------------------------- */
#define BSP_TP_ENABLE       1

#define BSP_TP_SWAP_XY      1
#define BSP_TP_FLIP_X       0
#define BSP_TP_FLIP_Y       0
#define BSP_TP_DEBUG_LOG    1       /* 1 = 串口打印 raw / 映射后坐标 */

/* 抬起去抖：连续读到多少次「无手指」才判定真正抬起。
 * AXS15231B 按住不动时会偶发一两帧误报无手指，不去抖会导致
 * 按下/松开每 20~50 ms 抖一次，长按计时永远归零（实测）。
 * 采样周期 10 ms，5 次 = 50 ms，肉眼看不出延迟。 */
#define BSP_TP_RELEASE_DEBOUNCE  5

/* LVGL 的输入采样周期。默认取 LV_DEF_REFR_PERIOD = 33 ms，
 * 意味着一次快速点按（按下+抬起 < 33 ms）有可能整个被漏掉，
 * 表现出来就是"点了要等一下才有反应"甚至"点了没反应"。降到 10 ms。 */
#define BSP_TP_READ_PERIOD_MS   10

/* =====================================================================
 * 6. 应用行为
 * ===================================================================== */
#define APP_LONGPRESS_MS        5000            /* 长按进入设置的时长 */
#define APP_SETTINGS_PASSWORD   "hjh123"        /* 进入设置的密码 */
#define APP_FW_VERSION          "V1.0"          /* 设置页显示的固件版本 */
#define APP_HEARTBEAT_MS        5000            /* 串口心跳周期，0 = 关闭 */

/* 横屏逻辑分辨率（旋转 90° 之后 LVGL 看到的大小） */
#define APP_UI_H_RES        ((BSP_LCD_ROTATE_90) ? BSP_LCD_V_RES : BSP_LCD_H_RES)
#define APP_UI_V_RES        ((BSP_LCD_ROTATE_90) ? BSP_LCD_H_RES : BSP_LCD_V_RES)

/* =====================================================================
 * 7. RS485（半双工，Modbus RTU 从站）
 * =====================================================================
 * ⚠ 下面三个引脚必须按你的原理图改，改错了收不到任何数据。
 *   TX  = ESP32 的 UART TX  →  收发器 DI
 *   RX  = ESP32 的 UART RX  ←  收发器 RO
 *   DE  = 收发器 DE 与 /RE 并在一起（高电平发送，低电平接收）
 *
 * 若板上 DE 直接固定为发送（有些板把 DE 接 3.3V），把
 * BSP_RS485_USE_DE 设为 0，此时只能发不能收，仅适合单向广播。
 * --------------------------------------------------------------------- */
#define BSP_RS485_UART_PORT     1               /* UART1，UART0 留给日志 */
#define BSP_PIN_RS485_TX        GPIO_NUM_4
#define BSP_PIN_RS485_RX        GPIO_NUM_5
#define BSP_PIN_RS485_DE        GPIO_NUM_6
#define BSP_RS485_USE_DE        1               /* 1 = 用 GPIO 控制收发方向 */

#define BSP_RS485_BAUD          9600
#define BSP_RS485_SLAVE_ADDR    1               /* 1~247，0 为广播 */

/* 帧间隔判定：Modbus RTU 规定 3.5 个字符时间。
 * 9600 下 8N1 的 3.5 字符约 3.65 ms，软件按至少 4 ms 空闲分帧。 */
#define BSP_RS485_FRAME_GAP_MS  4

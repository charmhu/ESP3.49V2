/* =====================================================================
 * bsp_rs485.c  —  RS485 半双工 + Modbus RTU 从站（功能码 03 / 06 / 16）
 * =====================================================================
 * 设计要点
 *   1. 不用 esp-modbus 组件，自己解帧：只依赖 UART 驱动，编译风险最小。
 *   2. 方向切换用 GPIO 手动控制（DE 与 /RE 并在一起），
 *      发送后靠 uart_wait_tx_idle_polling() 保证最后一个停止位真正发完，
 *      不会出现「刚发完就切回接收、把末字节截断」的经典问题。
 *   3. 帧边界用「空闲间隔」判定：Modbus RTU 规定 3.5 字符时间，
 *      9600 下约 4 ms。
 * ===================================================================== */

#include "bsp_rs485.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "user_config.h"

static const char *TAG = "rs485";

#define RS485_UART      ((uart_port_t)BSP_RS485_UART_PORT)

/* Modbus 功能码 */
#define MB_FC_READ_HOLDING      0x03
#define MB_FC_WRITE_SINGLE      0x06
#define MB_FC_WRITE_MULTIPLE    0x10

/* 异常码 */
#define MB_EXC_ILLEGAL_FUNC     0x01
#define MB_EXC_ILLEGAL_ADDR     0x02
#define MB_EXC_ILLEGAL_VALUE    0x03

static uint16_t s_regs[BSP_RS485_REG_COUNT];
static uint8_t  s_slave_addr = BSP_RS485_SLAVE_ADDR;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_nvs_ready;

static uint32_t s_rx_frames;
static uint32_t s_tx_frames;
static uint32_t s_exc_cnt;

/* ---------------------------------------------------------------------
 * CRC16 / Modbus：多项式 0xA001，初值 0xFFFF，低位在前
 * ------------------------------------------------------------------- */
static uint16_t mb_crc16(const uint8_t *buf, int len)
{
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < len; i++) {
        crc ^= (uint16_t)buf[i];
        for (int b = 0; b < 8; b++) {
            if (crc & 0x0001) {
                crc = (uint16_t)((crc >> 1) ^ 0xA001);
            } else {
                crc = (uint16_t)(crc >> 1);
            }
        }
    }
    return crc;
}

/* ---------------------------------------------------------------------
 * 发送：拉高 DE → 发 → 等发送器真正空闲 → 拉低 DE
 * ------------------------------------------------------------------- */
static void rs485_send(const uint8_t *buf, int len)
{
#if BSP_RS485_USE_DE
    gpio_set_level(BSP_PIN_RS485_DE, 1);
    esp_rom_delay_us(80);           /* 等收发器方向建立 */
#endif

    uart_write_bytes(RS485_UART, buf, len);
    uart_wait_tx_idle_polling(RS485_UART);

#if BSP_RS485_USE_DE
    esp_rom_delay_us(80);           /* 最后一个停止位离开发送器后再放开总线 */
    gpio_set_level(BSP_PIN_RS485_DE, 0);
#endif

    s_tx_frames++;
}

static void send_exception(uint8_t addr, uint8_t fc, uint8_t code)
{
    uint8_t r[5];
    r[0] = addr;
    r[1] = (uint8_t)(fc | 0x80);
    r[2] = code;
    uint16_t crc = mb_crc16(r, 3);
    r[3] = (uint8_t)(crc & 0xFF);
    r[4] = (uint8_t)(crc >> 8);
    rs485_send(r, 5);
    s_exc_cnt++;
}

static bool reg_range_ok(uint16_t start, uint16_t count)
{
    return ((uint32_t)start + (uint32_t)count) <= (uint32_t)BSP_RS485_REG_COUNT;
}

/* ---------------------------------------------------------------------
 * 解一帧并应答
 * ------------------------------------------------------------------- */
static void mb_handle_frame(const uint8_t *f, int len)
{
    if (len < 4) {
        return;
    }

    /* 收到帧就打印前几个字节：这是排查接线/波特率最快的手段。
     * 有这行 → 总线通了，问题在协议；没有这行 → 物理层没通。 */
    ESP_LOGI(TAG, "收到 %d 字节: %02X %02X %02X %02X %02X %02X %02X %02X",
             len, f[0], f[1], f[2], f[3],
             (len > 4) ? f[4] : 0, (len > 5) ? f[5] : 0,
             (len > 6) ? f[6] : 0, (len > 7) ? f[7] : 0);

    s_rx_frames++;      /* 统计「总线上看到的帧」，不区分地址/CRC，便于排查 */

    uint16_t crc = (uint16_t)f[len - 2] | ((uint16_t)f[len - 1] << 8);
    if (crc != mb_crc16(f, len - 2)) {
        ESP_LOGW(TAG, "CRC 错误，丢弃 %d 字节", len);
        return;
    }

    uint8_t addr = f[0];
    if (addr == 0) {
        ESP_LOGD(TAG, "忽略广播帧");
        return;
    }
    if (addr != bsp_rs485_get_slave_addr()) {
        return;
    }

    uint8_t fc = f[1];

    switch (fc) {
    /* ---------- 03 读保持寄存器 ---------- */
    case MB_FC_READ_HOLDING: {
        if (len != 8) {
            return;
        }
        uint16_t start = (uint16_t)(((uint16_t)f[2] << 8) | f[3]);
        uint16_t count = (uint16_t)(((uint16_t)f[4] << 8) | f[5]);
        if (count == 0 || count > 125 || !reg_range_ok(start, count)) {
            send_exception(addr, fc, MB_EXC_ILLEGAL_ADDR);
            return;
        }

        uint8_t r[260];
        int p = 0;
        r[p++] = addr;
        r[p++] = fc;
        r[p++] = (uint8_t)(count * 2);
        portENTER_CRITICAL(&s_state_mux);
        if (addr != s_slave_addr) {
            portEXIT_CRITICAL(&s_state_mux);
            return;
        }
        for (uint16_t i = 0; i < count; i++) {
            uint16_t v = s_regs[start + i];
            r[p++] = (uint8_t)(v >> 8);
            r[p++] = (uint8_t)(v & 0xFF);
        }
        portEXIT_CRITICAL(&s_state_mux);
        uint16_t c = mb_crc16(r, p);
        r[p++] = (uint8_t)(c & 0xFF);
        r[p++] = (uint8_t)(c >> 8);
        rs485_send(r, p);
        break;
    }

    /* ---------- 06 写单个寄存器 ---------- */
    case MB_FC_WRITE_SINGLE: {
        if (len != 8) {
            return;
        }
        uint16_t start = (uint16_t)(((uint16_t)f[2] << 8) | f[3]);
        uint16_t val   = (uint16_t)(((uint16_t)f[4] << 8) | f[5]);
        if (!reg_range_ok(start, 1)) {
            send_exception(addr, fc, MB_EXC_ILLEGAL_ADDR);
            return;
        }
        portENTER_CRITICAL(&s_state_mux);
        if (addr != s_slave_addr) {
            portEXIT_CRITICAL(&s_state_mux);
            return;
        }
        s_regs[start] = val;
        portEXIT_CRITICAL(&s_state_mux);
        rs485_send(f, 8);           /* 正常响应 = 原帧回显 */
        break;
    }

    /* ---------- 16 写多个寄存器 ---------- */
    case MB_FC_WRITE_MULTIPLE: {
        if (len < 9) {
            return;
        }
        uint16_t start = (uint16_t)(((uint16_t)f[2] << 8) | f[3]);
        uint16_t count = (uint16_t)(((uint16_t)f[4] << 8) | f[5]);
        uint8_t  bytes = f[6];
        if (count == 0 || count > 123 || bytes != (uint8_t)(count * 2) ||
            !reg_range_ok(start, count) || len != (9 + bytes)) {
            send_exception(addr, fc, MB_EXC_ILLEGAL_ADDR);
            return;
        }
        portENTER_CRITICAL(&s_state_mux);
        if (addr != s_slave_addr) {
            portEXIT_CRITICAL(&s_state_mux);
            return;
        }
        for (uint16_t i = 0; i < count; i++) {
            s_regs[start + i] = (uint16_t)(((uint16_t)f[7 + i * 2] << 8) | f[8 + i * 2]);
        }
        portEXIT_CRITICAL(&s_state_mux);
        uint8_t r[8];
        memcpy(r, f, 6);            /* 地址 + 功能码 + 起始 + 数量 */
        uint16_t c = mb_crc16(r, 6);
        r[6] = (uint8_t)(c & 0xFF);
        r[7] = (uint8_t)(c >> 8);
        rs485_send(r, 8);
        break;
    }

    default:
        send_exception(addr, fc, MB_EXC_ILLEGAL_FUNC);
        break;
    }
}

/* ---------------------------------------------------------------------
 * 接收任务：按空闲间隔切帧
 * ------------------------------------------------------------------- */
static void rs485_task(void *arg)
{
    (void)arg;

    uint8_t  buf[260];
    int      len = 0;
    int64_t  last_us = 0;
    const int64_t gap_us = (int64_t)BSP_RS485_FRAME_GAP_MS * 1000;

    for (;;) {
        uint8_t b;
        TickType_t wait = pdMS_TO_TICKS(1);
        int n = uart_read_bytes(RS485_UART, &b, 1, wait ? wait : 1);
        int64_t now = esp_timer_get_time();

        if (n == 1) {
            if (len > 0 && (now - last_us) >= gap_us) {
                mb_handle_frame(buf, len);
                len = 0;
            }
            if (len < (int)sizeof(buf)) {
                buf[len++] = b;
            } else {
                len = 0;                    /* 溢出，整帧丢弃 */
            }
            last_us = now;
        } else if (len > 0 && (now - last_us) >= gap_us) {
            mb_handle_frame(buf, len);
            len = 0;
        }
    }
}

/* ---------------------------------------------------------------------
 * 对外接口
 * ------------------------------------------------------------------- */
esp_err_t bsp_rs485_init(void)
{
    esp_err_t nvs_err = nvs_flash_init();
    s_nvs_ready = nvs_err == ESP_OK;
    if (s_nvs_ready) {
        nvs_handle_t handle;
        nvs_err = nvs_open("rs485", NVS_READONLY, &handle);
        if (nvs_err == ESP_OK) {
            uint8_t stored = 0;
            nvs_err = nvs_get_u8(handle, "role_addr", &stored);
            nvs_close(handle);
            if (nvs_err == ESP_OK && (stored == 4 || stored == 5 || stored == 6 || stored == 8)) {
                s_slave_addr = stored;
            } else if (nvs_err == ESP_OK) {
                ESP_LOGW(TAG, "已保存的角色地址无效: %u，使用未配置地址 %u",
                         (unsigned)stored, (unsigned)s_slave_addr);
            } else if (nvs_err != ESP_ERR_NVS_NOT_FOUND) {
                ESP_LOGE(TAG, "读取角色地址失败: %s", esp_err_to_name(nvs_err));
            }
        } else if (nvs_err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGE(TAG, "打开角色配置失败: %s", esp_err_to_name(nvs_err));
        }
    } else {
        ESP_LOGE(TAG, "NVS 初始化失败，角色无法保存: %s", esp_err_to_name(nvs_err));
    }

#if BSP_RS485_USE_DE
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BSP_PIN_RS485_DE),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "DE 引脚配置失败");
    gpio_set_level(BSP_PIN_RS485_DE, 0);        /* 默认处于接收 */
#endif

    uart_config_t cfg = {
        .baud_rate  = BSP_RS485_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_RETURN_ON_ERROR(uart_driver_install(RS485_UART, 1024, 1024, 0, NULL, 0),
                        TAG, "UART 驱动安装失败");
    ESP_RETURN_ON_ERROR(uart_param_config(RS485_UART, &cfg), TAG, "UART 参数配置失败");
    ESP_RETURN_ON_ERROR(uart_set_pin(RS485_UART, BSP_PIN_RS485_TX, BSP_PIN_RS485_RX,
                                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE),
                        TAG, "UART 引脚配置失败");

    memset(s_regs, 0, sizeof(s_regs));
    s_regs[4] = 0x0001;             /* 控制字默认「启动」，与界面初始高亮一致 */
    s_regs[5] = 1;                  /* 运行状态 = 运行 */
    s_regs[6] = 1;                  /* 固件 1.0 */

    if (xTaskCreate(rs485_task, "rs485", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "从站任务创建失败");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Modbus RTU 从站就绪：%d 8N1  地址=%u  TX=IO%d RX=IO%d DE=IO%d",
             BSP_RS485_BAUD, (unsigned)s_slave_addr,
             (int)BSP_PIN_RS485_TX, (int)BSP_PIN_RS485_RX,
#if BSP_RS485_USE_DE
             (int)BSP_PIN_RS485_DE
#else
             -1
#endif
             );
    return ESP_OK;
}

esp_err_t bsp_rs485_set_slave_addr(uint8_t addr)
{
    if (addr != 4 && addr != 5 && addr != 6 && addr != 8) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_nvs_ready) {
        ESP_LOGE(TAG, "NVS 不可用，无法保存角色");
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open("rs485", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "打开角色配置失败: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_u8(handle, "role_addr", addr);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "保存角色地址失败: %s", esp_err_to_name(err));
        return err;
    }
    portENTER_CRITICAL(&s_state_mux);
    if (s_slave_addr != addr) {
        s_regs[0] = 0;
        s_regs[1] = 0;
        s_regs[4] = 0;
        s_regs[5] = 0;
        s_slave_addr = addr;
    }
    portEXIT_CRITICAL(&s_state_mux);
    ESP_LOGI(TAG, "角色地址已保存: %u", (unsigned)addr);
    return ESP_OK;
}

uint8_t bsp_rs485_get_slave_addr(void)
{
    portENTER_CRITICAL(&s_state_mux);
    uint8_t addr = s_slave_addr;
    portEXIT_CRITICAL(&s_state_mux);
    return addr;
}

void bsp_rs485_reg_set(uint16_t idx, uint16_t val)
{
    if (idx < BSP_RS485_REG_COUNT) {
        portENTER_CRITICAL(&s_state_mux);
        s_regs[idx] = val;
        portEXIT_CRITICAL(&s_state_mux);
    }
}

uint16_t bsp_rs485_reg_get(uint16_t idx)
{
    portENTER_CRITICAL(&s_state_mux);
    uint16_t value = (idx < BSP_RS485_REG_COUNT) ? s_regs[idx] : 0;
    portEXIT_CRITICAL(&s_state_mux);
    return value;
}

void bsp_rs485_get_display_values(uint16_t *value0, uint16_t *value1)
{
    portENTER_CRITICAL(&s_state_mux);
    *value0 = s_regs[0];
    *value1 = s_regs[1];
    portEXIT_CRITICAL(&s_state_mux);
}

uint32_t bsp_rs485_rx_frames(void)  { return s_rx_frames; }
uint32_t bsp_rs485_tx_frames(void)  { return s_tx_frames; }
uint32_t bsp_rs485_exc_count(void)  { return s_exc_cnt;  }

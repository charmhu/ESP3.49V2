#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LCD349_DESKTOP 1
typedef int esp_err_t;
typedef int nvs_handle_t;
typedef int uart_port_t;
typedef int portMUX_TYPE;
typedef unsigned TickType_t;
typedef struct {
    uint64_t pin_bit_mask;
    int mode, pull_up_en, pull_down_en, intr_type;
} gpio_config_t;
typedef struct {
    int baud_rate, data_bits, parity, stop_bits, flow_ctrl, source_clk;
} uart_config_t;

#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NO_MEM 0x105
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define GPIO_NUM_4 4
#define GPIO_NUM_5 5
#define GPIO_NUM_6 6
#define GPIO_MODE_OUTPUT 0
#define GPIO_PULLUP_DISABLE 0
#define GPIO_PULLDOWN_DISABLE 0
#define GPIO_INTR_DISABLE 0
#define UART_DATA_8_BITS 0
#define UART_PARITY_DISABLE 0
#define UART_STOP_BITS_1 0
#define UART_HW_FLOWCTRL_DISABLE 0
#define UART_SCLK_DEFAULT 0
#define UART_PIN_NO_CHANGE (-1)
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(...) ((void)0)
#define portEXIT_CRITICAL(...) ((void)0)
#define pdMS_TO_TICKS(x) (x)
#define pdPASS 1
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGD(...) ((void)0)
#define ESP_RETURN_ON_ERROR(expr, ...) do { esp_err_t e_ = (expr); if (e_ != ESP_OK) return e_; } while (0)
#define gpio_config(...) ESP_OK
#define gpio_set_level(...) ESP_OK
#define uart_driver_install(...) ESP_OK
#define uart_param_config(...) ESP_OK
#define uart_set_pin(...) ESP_OK
#define uart_read_bytes(...) 0
#define uart_wait_tx_idle_polling(...) ESP_OK
#define esp_rom_delay_us(...) ((void)0)
#define esp_timer_get_time(...) 0
#define xTaskCreate(...) pdPASS
#define esp_err_to_name(...) "host test"

static bool has_saved;
static bool commit_fails;
static bool init_fails;
static uint8_t saved_address;
static uint8_t staged_address;
static uint8_t sent[260];
static int sent_length;

static esp_err_t nvs_flash_init(void)
{
    return init_fails ? ESP_ERR_INVALID_STATE : ESP_OK;
}
static esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle)
{
    (void)name;
    if (mode == NVS_READONLY && !has_saved) return ESP_ERR_NVS_NOT_FOUND;
    *handle = 1;
    return ESP_OK;
}
static esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value)
{
    (void)handle; (void)key;
    if (!has_saved) return ESP_ERR_NVS_NOT_FOUND;
    *value = saved_address;
    return ESP_OK;
}
static esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value)
{
    (void)handle; (void)key;
    staged_address = value;
    return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t handle)
{
    (void)handle;
    if (commit_fails) return ESP_ERR_INVALID_STATE;
    has_saved = true;
    saved_address = staged_address;
    return ESP_OK;
}
static void nvs_close(nvs_handle_t handle) { (void)handle; }
static int uart_write_bytes(int port, const void *data, size_t length)
{
    (void)port;
    assert(length <= sizeof(sent));
    memcpy(sent, data, length);
    sent_length = (int)length;
    return (int)length;
}

#include "../main/bsp_rs485.c"

static void request(uint8_t *frame, int payload_length)
{
    uint16_t crc = mb_crc16(frame, payload_length);
    frame[payload_length] = (uint8_t)crc;
    frame[payload_length + 1] = (uint8_t)(crc >> 8);
    sent_length = 0;
    mb_handle_frame(frame, payload_length + 2);
}

int main(void)
{
    assert(bsp_rs485_init() == ESP_OK && bsp_rs485_get_slave_addr() == 1);
    assert(bsp_rs485_set_slave_addr(2) == ESP_ERR_INVALID_ARG);
    bsp_rs485_reg_set(0, 80);
    bsp_rs485_reg_set(1, (uint16_t)-80);
    bsp_rs485_reg_set(4, 4);
    assert(bsp_rs485_set_slave_addr(4) == ESP_OK && saved_address == 4);
    assert(bsp_rs485_get_slave_addr() == 4);
    assert(bsp_rs485_reg_get(0) == 0 && bsp_rs485_reg_get(1) == 0);
    assert(bsp_rs485_reg_get(4) == 0 && bsp_rs485_reg_get(5) == 0);

    uint8_t write[] = {4, 6, 0, 0, 0, 80, 0, 0};
    request(write, 6);
    assert(sent_length == 8 && bsp_rs485_reg_get(0) == 80);
    uint8_t pair[] = {4, 0x10, 0, 0, 0, 2, 4, 0, 160, 0xFF, 0xB0, 0, 0};
    request(pair, 11);
    assert(sent_length == 8);
    uint16_t v0, v1;
    bsp_rs485_get_display_values(&v0, &v1);
    assert(v0 == 160 && v1 == (uint16_t)-80);
    uint8_t read[] = {4, 3, 0, 0, 0, 2, 0, 0};
    request(read, 6);
    assert(sent_length == 9 && sent[2] == 4 && sent[3] == 0 && sent[4] == 160);
    assert(sent[5] == 0xFF && sent[6] == 0xB0 && mb_crc16(sent, 7) == (sent[7] | sent[8] << 8));

    commit_fails = true;
    assert(bsp_rs485_set_slave_addr(6) == ESP_ERR_INVALID_STATE);
    assert(bsp_rs485_get_slave_addr() == 4 && saved_address == 4);
    bsp_rs485_get_display_values(&v0, &v1);
    assert(v0 == 160 && v1 == (uint16_t)-80);
    commit_fails = false;
    assert(bsp_rs485_set_slave_addr(6) == ESP_OK && saved_address == 6);
    assert(bsp_rs485_reg_get(0) == 0 && bsp_rs485_reg_get(1) == 0);
    request(write, 6);
    assert(sent_length == 0 && bsp_rs485_reg_get(0) == 0);

    uint8_t malformed[] = {6, 6, 0, 0, 0, 80, 0xAA, 0, 0};
    request(malformed, 7);
    assert(sent_length == 0 && bsp_rs485_reg_get(0) == 0);
    uint8_t bad_crc[] = {6, 6, 0, 0, 0, 80, 0, 0};
    sent_length = 0;
    mb_handle_frame(bad_crc, sizeof(bad_crc));
    assert(sent_length == 0 && bsp_rs485_reg_get(0) == 0);

    s_slave_addr = BSP_RS485_SLAVE_ADDR;
    assert(bsp_rs485_init() == ESP_OK && bsp_rs485_get_slave_addr() == 6);
    init_fails = true;
    s_slave_addr = BSP_RS485_SLAVE_ADDR;
    assert(bsp_rs485_init() == ESP_OK);
    assert(bsp_rs485_set_slave_addr(8) == ESP_ERR_INVALID_STATE);
    assert(bsp_rs485_get_slave_addr() == 1 && saved_address == 6);
    puts("3.49 RS485 host tests passed");
    return 0;
}

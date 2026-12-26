#include <stddef.h>
#include "modbus_slave.h"
#include "user_config.h"
#include "wifi_mgr.h"

static uint8_t address = BSP_MODBUS_DEFAULT_ADDRESS;
static uint32_t scan_generation;
static ver_state_t version_state = VER_IDLE;

uint8_t modbus_slave_get_address(void) { return address; }

void modbus_slave_get_percentages(int16_t *left, int16_t *right)
{
    *left = 0;
    *right = 0;
}

esp_err_t modbus_slave_set_address(uint8_t addr)
{
    if (!addr || addr > 247) return ESP_ERR_INVALID_ARG;
    address = addr;
    return ESP_OK;
}

void version_check_start(void) { version_state = VER_FAILED; }
ver_state_t version_check_state(void) { return version_state; }
const char *version_check_msg(void) { return "未连接网络"; }

bool wifi_mgr_is_connected(void) { return false; }
bool wifi_mgr_is_connecting(void) { return false; }
const char *wifi_mgr_status_text(void) { return "未连接"; }
const char *wifi_mgr_ssid(void) { return ""; }
const char *wifi_mgr_ip(void) { return ""; }
void wifi_mgr_scan_start(void) { ++scan_generation; }
uint32_t wifi_mgr_scan_generation(void) { return scan_generation; }
bool wifi_mgr_scan_busy(void) { return false; }
int wifi_mgr_scan_count(void) { return 0; }
bool wifi_mgr_scan_get(int idx, wifi_ap_t *out) { return false; }
void wifi_mgr_disconnect(void) {}
void wifi_mgr_connect_async(const char *ssid, const char *pass) {}

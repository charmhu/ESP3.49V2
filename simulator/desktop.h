#pragma once

#include <stdint.h>
#include <stdio.h>
#include "amoled216/esp_err.h"

#define ESP_LOGI(tag, fmt, ...) printf("[%s] " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) fprintf(stderr, "[%s] " fmt "\n", tag, ##__VA_ARGS__)

void bsp_rs485_reg_set(uint16_t idx, uint16_t val);
uint16_t bsp_rs485_reg_get(uint16_t idx);
void bsp_rs485_get_display_values(uint16_t *value0, uint16_t *value1);
uint8_t bsp_rs485_get_slave_addr(void);
esp_err_t bsp_rs485_set_slave_addr(uint8_t addr);

/* =====================================================================
 * bsp_rs485.h  —  RS485 半双工 + Modbus RTU 从站
 * ===================================================================== */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 保持寄存器数量，主站可用 03/06/16 访问 0 ~ BSP_RS485_REG_COUNT-1 */
#define BSP_RS485_REG_COUNT     16

/* ---------------------------------------------------------------------
 * 寄存器约定（应用层）
 *   0   侧推前百分比（地址 4/5）或方向角度（地址 6/8）
 *   1   侧推后百分比（地址 4/5）或档位百分比（地址 6/8）
 *   2~3 预留（保留原始寄存器读写）
 *   4   控制字      bit0=启动  bit1=同步  bit2=停止
 *   5   运行状态    0=停止  1=运行
 *   6   固件主版本
 *   7   固件次版本
 *   8~15 预留
 * --------------------------------------------------------------------- */

/** 初始化 UART + DE 引脚并启动从站任务。失败不影响显示，仅 485 不可用。 */
esp_err_t bsp_rs485_init(void);

/** 保存角色地址 4/5/6/8 至 NVS，成功后立即生效。 */
esp_err_t bsp_rs485_set_slave_addr(uint8_t addr);
uint8_t   bsp_rs485_get_slave_addr(void);

/** 应用层读写寄存器：主站写入后由 UI 读取，UI 也可写入供主站读 */
void      bsp_rs485_reg_set(uint16_t idx, uint16_t val);
uint16_t  bsp_rs485_reg_get(uint16_t idx);
void      bsp_rs485_get_display_values(uint16_t *value0, uint16_t *value1);

/** 统计量，供串口心跳观察 */
uint32_t  bsp_rs485_rx_frames(void);
uint32_t  bsp_rs485_tx_frames(void);
uint32_t  bsp_rs485_exc_count(void);

#ifdef __cplusplus
}
#endif

/**
 * @file    lv_mem_psram.c
 * @brief   把 LVGL 的堆放到 PSRAM
 *
 * 背景：sdkconfig 里 LV_USE_BUILTIN_MALLOC 会在内部 SRAM 里放一个
 * LV_MEM_SIZE_KILOBYTES(64KB) 的静态数组，这对我们很浪费 —— 内部 SRAM
 * 还要留给 DMA 刷屏缓冲。
 *
 * 改为 LV_USE_CUSTOM_MALLOC 后由本文件提供 7 个函数：
 *   lv_mem_init / lv_mem_deinit      —— LVGL 自己不提供，必须由应用实现
 *   lv_malloc_core / lv_free_core / lv_realloc_core
 *   lv_mem_monitor_core / lv_mem_test_core
 * 全部走 heap_caps_xxx(MALLOC_CAP_SPIRAM)。LVGL 的堆只放 UI 对象/样式，
 * 不参与 DMA，放 PSRAM 完全安全。
 *
 * 注意：分配失败时回退到内部 RAM，避免极端情况下 UI 直接崩掉。
 */
#include <string.h>

#include "lvgl.h"
#include "esp_heap_caps.h"

#define LV_PSRAM_CAPS   (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define LV_FALLBACK_CAPS (MALLOC_CAP_8BIT)

/* LVGL 的 builtin / clib 等后端各自实现了这两个函数，但 CUSTOM 后端
 * 故意不提供 —— 它把「怎么初始化堆」完全交给应用。我们直接用系统堆，
 * 没有私有池要建，所以留空即可。
 * 缺了它们会链接报错：undefined reference to `lv_mem_init'（lv_init.c 调用）。 */
void lv_mem_init(void)
{
}

void lv_mem_deinit(void)
{
}

void * lv_malloc_core(size_t size)
{
    void *p = heap_caps_malloc(size, LV_PSRAM_CAPS);
    if (p == NULL) {
        p = heap_caps_malloc(size, LV_FALLBACK_CAPS);
    }
    return p;
}

void lv_free_core(void * p)
{
    heap_caps_free(p);
}

void * lv_realloc_core(void * p, size_t new_size)
{
    void *np = heap_caps_realloc(p, new_size, LV_PSRAM_CAPS);
    if (np == NULL) {
        np = heap_caps_realloc(p, new_size, LV_FALLBACK_CAPS);
    }
    return np;
}

void lv_mem_monitor_core(lv_mem_monitor_t * mon_p)
{
    if (mon_p == NULL) {
        return;
    }
    memset(mon_p, 0, sizeof(*mon_p));

    multi_heap_info_t info;
    heap_caps_get_info(&info, LV_PSRAM_CAPS);

    /* ESP-IDF 的 multi_heap_info_t 没有 total_bytes 字段，
     * 总量 = 已分配 + 空闲 */
    size_t total = info.total_free_bytes + info.total_allocated_bytes;

    mon_p->total_size = total;
    mon_p->free_size  = info.total_free_bytes;
    mon_p->used_pct   = (total > 0)
                        ? (uint8_t)(info.total_allocated_bytes * 100 / total)
                        : 0;
}

lv_result_t lv_mem_test_core(void)
{
    /* 简单自检：分配/释放一小块 */
    void *p = lv_malloc_core(64);
    if (p == NULL) {
        return LV_RESULT_INVALID;
    }
    lv_free_core(p);
    return LV_RESULT_OK;
}

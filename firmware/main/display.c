#include "display.h"
#include "esp_log.h"
#include "esp_lcd_touch.h"
#include "esp_lv_adapter.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "bsp/touch.h"
#include "heap_report.h"

static const char *TAG = "display";

/* CO5300 needs even start / odd end coordinates (same as the BSP rounder) */
static void rounder_cb(lv_event_t *e)
{
    lv_area_t *a = (lv_area_t *)lv_event_get_param(e);
    a->x1 = (a->x1 >> 1) << 1;
    a->y1 = (a->y1 >> 1) << 1;
    a->x2 = ((a->x2 >> 1) << 1) + 1;
    a->y2 = ((a->y2 >> 1) << 1) + 1;
}

lv_display_t *charm_display_start(void)
{
    esp_lv_adapter_config_t acfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    acfg.stack_in_psram = false;   /* LVGL task may hit NVS (reset/trust): keep its stack internal */
    if (esp_lv_adapter_init(&acfg) != ESP_OK) return NULL;

    /* SPI max transfer = one draw buffer, so no full-frame DMA descriptors/bounce buffers */
    const bsp_display_config_t pcfg = {
        .max_transfer_sz = BSP_LCD_H_RES * CHARM_DRAW_BUF_LINES * BSP_LCD_BITS_PER_PIXEL / 8,
    };
    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (bsp_display_new(&pcfg, &panel, &io) != ESP_OK) return NULL;

    esp_lv_adapter_display_config_t dcfg = ESP_LV_ADAPTER_DISPLAY_SPI_WITHOUT_PSRAM_DEFAULT_CONFIG(
        panel, io, BSP_LCD_H_RES, BSP_LCD_V_RES, ESP_LV_ADAPTER_ROTATE_0);
    dcfg.profile.buffer_height = CHARM_DRAW_BUF_LINES;
    dcfg.profile.use_psram = false;
    dcfg.profile.require_double_buffer = true;   /* 2 x 18.6 KB internal: render while DMA sends */
    lv_display_t *disp = esp_lv_adapter_register_display(&dcfg);
    if (!disp) return NULL;
    lv_display_add_event_cb(disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    heap_report("after draw buffers");

    const bsp_display_cfg_t bcfg = {
        .lv_adapter_cfg = acfg,
        .rotation = ESP_LV_ADAPTER_ROTATE_0,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
        .touch_flags = {.swap_xy = 0, .mirror_x = 1, .mirror_y = 1},   /* BSP + Brookesia values */
    };
    esp_lcd_touch_handle_t tp = NULL;
    if (bsp_touch_new(&bcfg, &tp) != ESP_OK) {
        ESP_LOGE(TAG, "touch init failed");
    } else {
        const esp_lv_adapter_touch_config_t tcfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, tp);
        if (!esp_lv_adapter_register_touch(&tcfg)) ESP_LOGE(TAG, "touch register failed");
    }
    bsp_display_brightness_init();
    if (esp_lv_adapter_start() != ESP_OK) return NULL;
    return disp;
}

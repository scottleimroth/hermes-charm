#pragma once
#include "lvgl.h"

/* Display + touch bring-up with draw buffers in INTERNAL DMA-capable RAM.
 * Why not bsp_display_start(): the BSP puts two 466x50 draw buffers in PSRAM. esp_lcd's SPI IO
 * does not mark color transfers as PSRAM-DMA, so every flush makes spi_master malloc a ~46 KB
 * internal DMA bounce buffer; once Wi-Fi takes its share of SRAM that fails
 * ("Failed to allocate priv TX buffer"). Same fix as Waveshare's Brookesia firmware. */
#define CHARM_DRAW_BUF_LINES 20

lv_display_t *charm_display_start(void);

#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

/* AXP2101 battery gauge (read-only use; we never change PMIC rails). */
esp_err_t power_init(i2c_master_bus_handle_t bus);
/* pct = -1 when no battery is connected */
void power_read(int *pct, bool *charging);

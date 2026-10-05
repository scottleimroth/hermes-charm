/* Over-the-air updates from the Pi bridge with rollback (see docs/OTA-PLAN.md). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "fw_manifest.h"

/* boot: log slot/state, start the 5-minute probation timer if this image is new, remember a rolled-back
 * version so it is never offered again */
void ota_boot_init(void);
/* first "bridge online" (TLS pin OK + key accepted): keep this image */
void ota_mark_good(void);
bool ota_on_probation(void);
const char *ota_running_label(void);
uint32_t ota_slot_size(void);
const char *ota_blocked_version(void);          /* "" if none */
/* one-shot message after a rollback ("Update 1.1.1 failed and was undone"), else NULL */
const char *ota_take_rollback_notice(void);
/* optional: install verified updates without the Install hold (NVS charm_ota/auto, default off) */
bool ota_get_auto(void);
void ota_set_auto(bool on);

/* streaming writer; all calls from one task. err gets a short reason for the screen/log. */
esp_err_t ota_writer_begin(const fw_manifest_t *m, char *err, size_t n);
esp_err_t ota_writer_write(const uint8_t *data, size_t len, char *err, size_t n);
esp_err_t ota_writer_finish(char *err, size_t n);   /* sha256 + esp_ota_end + set boot slot */
void ota_writer_abort(void);
uint32_t ota_writer_written(void);

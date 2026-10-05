/* OTA manifest from the Pi bridge: parse, version rules, ECDSA P-256 signature check, image header
 * check. Portable (cJSON + mbedTLS only) so the host tests run the same code as the charm. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FW_PROJECT        "hermes_charm"
#define FW_NOTES_MAX      120
#define FW_HEAD_BYTES     112   /* image header + segment header + esp_app_desc_t up to project_name */

typedef struct {
    char project[33];
    char version[24];
    uint32_t size;
    char sha256[65];          /* lowercase hex */
    char notes[FW_NOTES_MAX + 1];
    uint8_t sig[96];
    size_t sig_len;
} fw_manifest_t;

typedef enum {
    FWM_OK = 0, FWM_BAD_JSON, FWM_BAD_FIELD, FWM_WRONG_PROJECT, FWM_NOT_NEWER, FWM_BLOCKED,
    FWM_TOO_BIG, FWM_BAD_SIG
} fwm_res_t;

const char *fwm_res_str(fwm_res_t r);
/* numeric x.y.z compare: <0, 0, >0; returns -100 if either string isn't x.y.z */
int fw_version_cmp(const char *a, const char *b);
fwm_res_t fw_manifest_parse(const char *json, fw_manifest_t *m);
/* "hermes-charm-fw|1|<project>|<version>|<size>|<sha256>|<notes>"; returns length or -1 */
int fw_manifest_canonical(const fw_manifest_t *m, char *out, size_t n);
bool fw_sig_verify(const uint8_t *pub_der, size_t pub_len, const uint8_t *msg, size_t msg_len,
                   const uint8_t *sig, size_t sig_len);
/* everything except the download: project, newer than running, not the blocked (rolled back) version,
 * fits the slot, signature valid. blocked may be "" */
fwm_res_t fw_manifest_check(const fw_manifest_t *m, const char *running, const char *blocked,
                            uint32_t slot_size, const uint8_t *pub_der, size_t pub_len);
/* first FW_HEAD_BYTES of the image: ESP magic, app-desc magic, project and version must match */
bool fw_image_head_ok(const uint8_t *head, const char *project, const char *version, char *why, size_t why_n);

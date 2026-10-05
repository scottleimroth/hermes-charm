#pragma once
/* USB provisioning: pure-C parsing/validation (host-testable, no ESP-IDF deps besides cJSON).
 * Line format (one line, <= CHARM_PROV_LINE_MAX bytes):
 *     CHARM-WIFI PING
 *     CHARM-WIFI <base64 of {"ssid":"..","password":"..", optional "bridge_url","charm_key","cert_fp"}>
 *   ssid+password may be left out when at least one bridge field is given (bridge-only update:
 *   the saved Wi-Fi list is kept as is).
 * Secrets never leave these buffers: callers must wipe charm_prov_t after use. */
#include <stdbool.h>
#include <stddef.h>

#define CHARM_PROV_PREFIX     "CHARM-WIFI"
#define CHARM_PROV_LINE_MAX   640    /* whole line incl. prefix */
#define CHARM_PROV_B64_MAX    600    /* base64 payload */
#define CHARM_PROV_JSON_MAX   448    /* decoded JSON */

typedef struct {
    char ssid[33];
    char pass[65];
    char bridge_url[128];
    char charm_key[96];
    char cert_fp_raw[130];
    bool has_wifi, has_url, has_key, has_fp;   /* bridge-only updates: has_wifi=false */
} charm_prov_t;

typedef enum {
    PROV_LINE_IGNORE = 0,   /* not for us (log noise, typing) */
    PROV_LINE_PING,
    PROV_LINE_PAYLOAD,      /* *arg points at the base64 payload */
    PROV_LINE_BAD,          /* our prefix but malformed */
} prov_line_t;

/* Classify one received line (no trailing newline). */
prov_line_t charm_prov_classify(const char *line, const char **arg);

/* Decode + validate the base64 JSON payload. Returns NULL on success, else a short error code
 * ("bad-base64", "bad-json", "ssid-missing", ...) that is safe to print (never contains input). */
const char *charm_prov_parse(const char *b64, charm_prov_t *out);

/* "MyHomeWiFi" -> "M***i (10 chars)". Never reveals more than the first and last byte. */
void charm_mask_ssid(const char *ssid, char *out, size_t cap);

/* Standard base64 decode (no newlines). Returns decoded length or -1. Exposed for tests. */
int charm_b64_decode(const char *in, size_t in_len, unsigned char *out, size_t cap);

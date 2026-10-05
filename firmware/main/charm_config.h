#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "wifi_list.h"

typedef struct {
    charm_wifi_t wifi[CHARM_WIFI_MAX];   /* saved networks, newest first */
    int n_wifi;
    char bridge_url[128];
    char charm_key[96];
    char cert_fp[65];      /* SHA-256 of the bridge leaf cert DER, 64 lowercase hex, "" = learn on first use */
    bool configured;
} charm_config_t;

esp_err_t charm_config_load(charm_config_t *cfg);
esp_err_t charm_config_save(const charm_config_t *cfg);
esp_err_t charm_config_set_fp(const char *fp_hex);
esp_err_t charm_config_erase(void);
/* "AB:CD:.." / "ab cd .." / "abcd.." -> 64 lowercase hex. Returns false if not a SHA-256. */
bool charm_fp_normalize(const char *in, char out[65]);

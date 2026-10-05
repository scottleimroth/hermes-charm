#pragma once
/* Saved Wi-Fi networks (pure C, host-tested). Newest first; the charm tries visible ones first,
 * in list order, then the rest (hidden SSIDs). Adding an SSID that is already saved updates its
 * password and moves it to the front; a full list drops the oldest (last) entry. */
#include <stdbool.h>

#define CHARM_WIFI_MAX 5

typedef struct {
    char ssid[33];
    char pass[65];
} charm_wifi_t;

/* returns the index the network now has (always 0), sets *dropped if the oldest entry was evicted */
int charm_wifi_add(charm_wifi_t list[CHARM_WIFI_MAX], int *n, const char *ssid, const char *pass, bool *dropped);

/* Order in which to try the saved networks: visible[i] says whether list[i] was seen in the last
 * scan. Fills order[] with indexes (visible first, list order kept) and returns how many. */
int charm_wifi_order(const charm_wifi_t list[CHARM_WIFI_MAX], int n, const bool visible[CHARM_WIFI_MAX],
                     int order[CHARM_WIFI_MAX]);

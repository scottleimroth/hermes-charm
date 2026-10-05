#include "wifi_list.h"
#include <stdio.h>
#include <string.h>

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

int charm_wifi_add(charm_wifi_t list[CHARM_WIFI_MAX], int *n, const char *ssid, const char *pass, bool *dropped)
{
    if (dropped) *dropped = false;
    if (*n < 0) *n = 0;
    if (*n > CHARM_WIFI_MAX) *n = CHARM_WIFI_MAX;
    int at = -1;
    for (int i = 0; i < *n; i++)
        if (strcmp(list[i].ssid, ssid) == 0) { at = i; break; }
    if (at < 0) {
        if (*n == CHARM_WIFI_MAX) {   /* evict the oldest */
            at = CHARM_WIFI_MAX - 1;
            if (dropped) *dropped = true;
        } else {
            at = (*n)++;
        }
    }
    /* shift [0, at) down by one, put the new one at the front */
    for (int i = at; i > 0; i--) list[i] = list[i - 1];
    wipe(&list[0], sizeof list[0]);
    snprintf(list[0].ssid, sizeof list[0].ssid, "%s", ssid);
    snprintf(list[0].pass, sizeof list[0].pass, "%s", pass);
    return 0;
}

int charm_wifi_order(const charm_wifi_t list[CHARM_WIFI_MAX], int n, const bool visible[CHARM_WIFI_MAX],
                     int order[CHARM_WIFI_MAX])
{
    int k = 0;
    if (n > CHARM_WIFI_MAX) n = CHARM_WIFI_MAX;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++)
            if (list[i].ssid[0] && (visible && visible[i]) == (pass == 0)) order[k++] = i;
    return k;
}

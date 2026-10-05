/* Host tests for the saved Wi-Fi list (wifi_list.c). */
#include <stdio.h>
#include <string.h>
#include "wifi_list.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
                      else printf("  ok  %s\n", #c); } while (0)

int main(void)
{
    charm_wifi_t l[CHARM_WIFI_MAX];
    memset(l, 0, sizeof l);
    int n = 0, order[CHARM_WIFI_MAX];
    bool dropped;

    printf("add\n");
    charm_wifi_add(l, &n, "Home", "homepass1", &dropped);
    CHECK(n == 1 && !strcmp(l[0].ssid, "Home") && !dropped);
    charm_wifi_add(l, &n, "Cafe", "", &dropped);
    CHECK(n == 2 && !strcmp(l[0].ssid, "Cafe") && !strcmp(l[1].ssid, "Home"));   /* newest first, list kept */
    charm_wifi_add(l, &n, "Home", "newpass99", &dropped);                           /* re-add = update + move up */
    CHECK(n == 2 && !strcmp(l[0].ssid, "Home") && !strcmp(l[0].pass, "newpass99") && !strcmp(l[1].ssid, "Cafe"));
    charm_wifi_add(l, &n, "Hotel", "hotelpass", &dropped);
    charm_wifi_add(l, &n, "Phone", "phonepass", &dropped);
    charm_wifi_add(l, &n, "Office", "officepw1", &dropped);
    CHECK(n == 5 && !dropped);
    charm_wifi_add(l, &n, "Airport", "airportpw", &dropped);                        /* full: oldest (Cafe) dropped */
    CHECK(n == 5 && dropped && !strcmp(l[0].ssid, "Airport"));
    int cafe = 0;
    for (int i = 0; i < n; i++) cafe |= !strcmp(l[i].ssid, "Cafe");
    CHECK(!cafe && !strcmp(l[4].ssid, "Home"));
    charm_wifi_add(l, &n, "Home", "homepass1", &dropped);                           /* existing in a full list */
    CHECK(n == 5 && !dropped && !strcmp(l[0].ssid, "Home") && !strcmp(l[4].ssid, "Hotel"));

    printf("order\n");
    bool vis[CHARM_WIFI_MAX] = {false, false, true, false, true};
    int k = charm_wifi_order(l, n, vis, order);
    CHECK(k == 5 && order[0] == 2 && order[1] == 4 && order[2] == 0 && order[3] == 1 && order[4] == 3);
    k = charm_wifi_order(l, n, NULL, order);
    CHECK(k == 5 && order[0] == 0 && order[4] == 4);
    CHECK(charm_wifi_order(l, 0, vis, order) == 0);

    printf(fails ? "FAILURES: %d\n" : "ALL PASS\n", fails);
    return fails != 0;
}

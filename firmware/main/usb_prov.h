#pragma once
#include <stdbool.h>
/* USB-Serial/JTAG provisioning listener (see usb_prov_parse.h for the protocol).
 * accept=true only in setup mode (no saved config, e.g. after "Hold 5 s = start over") or while
 * the bridge key is still missing; otherwise it answers but refuses changes. */
void usb_prov_start(bool accept);
/* open USB setup later, e.g. when the "add Wi-Fi" hotspot comes up on the road */
void usb_prov_set_accept(bool accept);

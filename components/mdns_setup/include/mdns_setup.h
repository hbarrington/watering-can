#pragma once

#include "esp_err.h"
#include "esp_netif.h"

// Starts the mDNS responder, so this device answers on the LAN as
// "<CONFIG_WC_MDNS_HOSTNAME>.local" -- resolvable out of the box from most
// phones/laptops/Macs/Linux boxes via Bonjour/Avahi, no router config
// needed. If `netif` is non-NULL, also sets the same value as that
// interface's DHCP client hostname (sent on its next DHCP request/
// renewal) -- whatever your network does with DHCP hostnames (a router's
// client list, a local DNS/search-domain setup, etc.) is between it and
// your network; this component doesn't know or need to know.
//
// Call after esp_netif_init() and the default event loop exist (i.e.
// after example_connect() or equivalent has run) -- pass the interface's
// own esp_netif_t* (e.g. get_example_netif() from protocol_examples_common)
// as `netif`, or NULL to skip the DHCP-hostname part and just start mDNS.
//
// CONFIG_WC_MDNS_HOSTNAME must be unique on your LAN if you're running
// more than one of these devices -- see its Kconfig help text for why the
// real value belongs only in a local, gitignored sdkconfig, never in
// sdkconfig.defaults.
//
// Not fatal to the caller on failure -- logs a warning and returns the
// underlying esp_err_t. A naming/discovery convenience shouldn't block
// the rest of app_main() from starting.
esp_err_t mdns_setup_start(esp_netif_t *netif);

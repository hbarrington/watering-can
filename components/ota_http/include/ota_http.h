#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

// Shared POST /ota handler for both firmware projects (src/'s web_api and
// pot/'s pot_api) -- extracted from src/'s original, hardware-validated
// web_api implementation so the two can't drift apart.
//
// Register it on your own server:
//   { .uri = "/ota", .method = HTTP_POST, .handler = ota_http_post_handler }
//
// Streams the raw firmware image in the request body into the next OTA
// partition (esp_ota_get_next_update_partition() -- whichever of ota_0/
// ota_1 isn't currently running), validates it in esp_ota_end(), marks it
// as the boot partition, responds {"ok":true,"rebooting":true}, and
// reboots into it. Requires a partition table with OTA slots
// (CONFIG_PARTITION_TABLE_TWO_OTA) to have actually been USB-flashed at
// least once -- otherwise it responds 500 and nothing is written.
//
// No authentication -- same LAN-trust model as the rest of this project.
esp_err_t ota_http_post_handler(httpd_req_t *req);

// Optional hook run immediately before esp_restart() after a successful
// update (after the HTTP response has been flushed). Meant for putting
// actuators into a known-safe state -- e.g. the pot module drives its pump
// and heat-mat relays off here, so a reboot landing mid-pulse doesn't leave
// them in whatever state the GPIOs float to during reset. Runs as late as
// possible so a control loop on another task can't re-energize anything in
// between. Pass NULL to clear. Not called on a failed update (the device
// keeps running the current firmware and nothing needs to be made safe).
void ota_http_set_before_restart(void (*cb)(void));

// Label of the app partition the running firmware booted from ("factory",
// "ota_0", or "ota_1") -- reported in each project's GET /status so an OTA
// round trip can be confirmed without a serial cable. Returns "unknown" if
// it can't be determined (shouldn't happen on a booted app).
const char *ota_http_running_partition_label(void);

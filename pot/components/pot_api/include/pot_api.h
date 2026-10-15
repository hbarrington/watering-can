#pragma once

#include "esp_err.h"

// Starts the pot module's read-only HTTP API:
//   GET /status -- {"moisture":{"available":,"percent":,"raw":,"millivolts":},
//                   "soil_temperature":{"available":false,"reason":...},
//                   "ph":{"available":false,"reason":...},
//                   "firmware_version":, "uptime_s":}
//
//   moisture reflects a real sensor read (see components/moisture_sensor).
//   soil_temperature and ph are stubs for now -- DS18B20 is owned but not
//   wired up yet, and the pH sensor isn't purchased yet (see
//   hardware_bom.md) -- both always report {"available": false, "reason":
//   "..."} until their drivers exist. Swapping in the real reading later
//   is meant to be a one-line change per sensor in pot_api.c (see the
//   comments on soil_temperature_to_json()/ph_to_json() there) -- the
//   JSON shape already matches what a real {available, value} reading
//   will return, same pattern as the light controller's dht11/temperature.
//
// No authentication -- same LAN-trust model as the light controller's
// web_api. Requires moisture_sensor_init() to already have run; a
// moisture read failure still returns 200 with {"available": false},
// same as the light controller's /temperature.
esp_err_t pot_api_start(void);

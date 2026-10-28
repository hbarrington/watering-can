#pragma once

#include "esp_err.h"

// Starts the pot module's read-only HTTP API:
//   GET /status -- {"moisture":{"available":,"percent":,"raw":,"millivolts":},
//                   "soil_temperature":{"available":,"temperature_c":,"temperature_f":}
//                     or {"available":false,"reason":...},
//                   "heat":{"available":,"heater_on":,"mode":"idle"|"heating"|"safety_fault",
//                           "fault_reason":"overtemp"|"stuck_heater" (omitted if none),
//                           "soil_temp_filtered_c":,"soil_temp_filtered_f":,
//                           "setpoint_c":,"setpoint_f":,"trend_c_per_min":}
//                     or {"available":false,"reason":...} before the first reading
//                     (see components/heat_control -- not yet wired on hardware),
//                   "ph":{"available":false,"reason":...},
//                   "firmware_version":, "uptime_s":}
//
//   moisture and soil_temperature reflect real sensor reads (see
//   components/moisture_sensor and components/ds18b20 respectively). ph
//   is still a stub -- the pH sensor isn't purchased yet (see
//   hardware_bom.md) -- always reporting {"available": false, "reason":
//   "..."} until it has a driver. Swapping in the real reading later is
//   meant to be a one-line change in pot_api.c (see the comment on
//   ph_to_json() there) -- the JSON shape already matches what a real
//   {available, value} reading will return, same pattern already used
//   for moisture/soil_temperature and the light controller's
//   dht11/temperature.
//
// No authentication -- same LAN-trust model as the light controller's
// web_api. Requires moisture_sensor_init() and ds18b20_init() to already
// have run; a sensor read failure still returns 200 with
// {"available": false} for that sensor, same as the light controller's
// /temperature.
esp_err_t pot_api_start(void);

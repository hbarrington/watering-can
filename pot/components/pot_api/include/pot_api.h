#pragma once

#include "esp_err.h"

// Starts the pot module's HTTP API:
//   GET /status -- {"moisture":{"available":,"percent":,"raw":,"millivolts":},
//                   "soil_temperature":{"available":,"temperature_c":,"temperature_f":}
//                     or {"available":false,"reason":...},
//                   "heat":{"available":,"override":{...see below},
//                           "heater_on":,"mode":"idle"|"heating"|"safety_fault"|"override",
//                           "fault_reason":"overtemp"|"stuck_heater" (omitted if none),
//                           "soil_temp_filtered_c":,"soil_temp_filtered_f":,
//                           "setpoint_c":,"setpoint_f":,"trend_c_per_min":}
//                     or {"available":false,"reason":...} before the first reading
//                     (see components/heat_control -- not yet wired on hardware),
//                   "water":{"available":,"override":{...see below},"pump_on":,
//                            "mode":"idle"|"watering"|"soaking"|"safety_fault"|"override",
//                            "fault_reason":"sensor_implausible"|"pump_not_responding"
//                              (omitted if none),
//                            "moisture_filtered_percent":,"last_watered_s_ago": or null,
//                            "safeguards":{"window_cap_reached":,"window_on_time_used_s":,
//                              "window_on_time_cap_s":,"window_hours":,
//                              "soak_lockout_active":,"soak_remaining_s":,
//                              "sensor_plausible":}}
//                     or {"available":false,"reason":...} before the first reading
//                     (see components/water_control -- not yet wired on hardware;
//                     pulse duration and window on-time cap are currently
//                     conservative placeholders, see README TODOs),
//                   "ph":{"available":false,"reason":...},
//                   "firmware_version":, "running_partition":"factory"|"ota_0"|"ota_1",
//                   "uptime_s":}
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
//   dht11/temperature. water.safeguards exposes each safety mechanism's
//   own state as an independent flag rather than a single fault_reason,
//   since (unlike heat's overtemp/stuck-heater) window_cap_reached,
//   soak_lockout_active, and sensor_plausible can all be true/false
//   independently of each other and of mode/fault_reason -- see
//   components/water_control.
//
//   POST /heat, POST /pump -- manual override of the warming-pad / pump
//                relay. Body: {"on": true|false, "duration_s": <optional
//                positive integer>}. Applied to the relay immediately and
//                suspends automatic control until it expires or is
//                resumed. ON is always time-limited: duration_s defaults to
//                WC_POT_{HEAT,WATER}_OVERRIDE_DEFAULT_S and may not exceed
//                ..._OVERRIDE_MAX_S. OFF with no duration_s holds until
//                resumed. Not persisted across reboots. Responds with
//                {"heat":{...}} / {"water":{...}}, the same object /status
//                returns. Errors use {"error": "..."}: 400 for a bad body or
//                an over-limit duration, 409 for POST /heat {"on":true}
//                before the first soil-temperature reading or during an
//                overtemp fault. See heat_control.h / water_control.h for
//                which safeguards still apply during an override.
//   POST /heat/resume, POST /pump/resume -- end the override (relay off)
//                and hand back to automatic control. Same response shape.
//
//   The "override" object in /status and the responses above is
//   {"active": false}, or {"active": true, "on":, "remaining_s": n | null}
//   (null = OFF with no expiry). While active, "mode" reads "override";
//   a latched fault still shows in "fault_reason".
//
//   POST /ota -- raw firmware image in the body; writes it to the next OTA
//                partition and reboots into it on success (components/
//                ota_http, shared with the light controller's web_api).
//                main.c registers a before-restart hook that drives the
//                pump and heat-mat relays off first.
//
// No authentication -- same LAN-trust model as the light controller's
// web_api. Anyone on the network can push firmware via /ota. Requires moisture_sensor_init() and ds18b20_init() to already
// have run; a sensor read failure still returns 200 with
// {"available": false} for that sensor, same as the light controller's
// /temperature.
esp_err_t pot_api_start(void);

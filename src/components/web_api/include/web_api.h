#pragma once

#include "esp_err.h"

// Starts the HTTP API server:
//   GET  /status       -- lights_on, schedule, override state, a "temperature" object
//                          (same {available, value(s)} shape as /temperature below --
//                          added so one poll gets both light state and ambient
//                          conditions, e.g. a single Home Assistant RESTful Sensor),
//                          firmware version, running_partition ("factory"/"ota_0"/"ota_1"), uptime
//   GET  /schedule      -- current ON/OFF window
//   PUT  /schedule       -- update the window (any subset of on_hour/on_minute/off_hour/off_minute),
//                          persists to NVS
//   POST /lights        -- {"on": true|false}; takes effect immediately (drives the
//                          relays right away rather than waiting for app_main's next
//                          poll), forces lights to that state until the next scheduled
//                          transition, then auto-clears
//   POST /resume         -- clears an active override and re-applies the schedule's own
//                          state immediately
//   GET  /temperature    -- {"available": true, "temperature_c":, "temperature_f":, "humidity_pct":}, or
//                          {"available": false, "reason":} if the DHT11 didn't answer
//   POST /ota            -- raw firmware image in the body; writes it to the next OTA
//                          partition and reboots into it on success
//
// No authentication -- same LAN-trust model as the rest of this project
// (WiFi password is the only gate). Anyone on the network can query/control
// this, including pushing new firmware via /ota.
//
// Requires WiFi to already be up (wifi_time_init()) and light_state_init()
// to have already run.
esp_err_t web_api_start(void);


GPIO for 



## Project Layout
* `src/` — the active firmware (ESP-IDF project), under development now.
* `samples/relay-demo/` — the original single-relay blink/wifi/sntp demo, left working as reference (see its own README's "Learnings" section for the relay wiring gotchas discovered there).
* `samples/gists/` — a reference ESP32 web-relay-control Arduino sketch, kept for ideas toward a future web-managed schedule.
* `vendor/` — untracked, local-only: full ESP-IDF checkout, Arduino ESP32 core, ESPAsyncWebServer. Used for building/reference, not shipped (the web API ended up using ESP-IDF's own `esp_http_server` instead of ESPAsyncWebServer -- see Learnings -- so this vendored copy is now unused, kept only for reference).
* `pot/` — ESP-IDF project for the Unit PoE-P4 tree-pot module (target `esp32p4`). Ethernet, calibrated moisture, and DS18B20 soil temperature are all validated on hardware now; a minimal read-only status API is code-complete (see Roadmap). `ph` is still a stub in that API pending its own driver.
* `components/` — ESP-IDF components shared between `src/` and `pot/` (currently `http_json`, generic JSON-over-HTTP response/body helpers, and `mdns_setup`, the mDNS/hostname responder). Wired into each project via `EXTRA_COMPONENT_DIRS` in their respective top-level `CMakeLists.txt`.
* `scripts/deploy.sh` — rsyncs the repo to the Pi ("watering-can", USB-attached) and builds/flashes a given project there; defaults to `src/` on `esp32`, override with `PROJECT_DIR`/`TARGET` env vars (e.g. `PROJECT_DIR=pot TARGET=esp32p4`) for `pot/`; see the script header for the rest of the overridable env vars (remote host/path, ESP-IDF export.sh location, serial port).

## System Diagram
One main module in the ceiling light fixture; one module per tree pot for sensing and local water/heat control. The pot modules are wired Ethernet + PoE (M5Stack Unit PoE-P4 — 3 owned, 1 more to buy) rather than WiFi, since the garage they'll run in already has a switch and dedicated Ethernet runs.

```mermaid
flowchart TB
    subgraph fixture["Ceiling Light Fixture — Main Module"]
        main_esp["ESP32 (main)<br/>WiFi STA + SNTP<br/>grow-light scheduler"]
        light_relays["Relay bank<br/>(2, configurable to 4)"]
        dht11["DHT11<br/>ambient air temp/humidity"]
        outlets["120V grow-light outlets"]
        dht11 --> main_esp
        main_esp --> light_relays
        light_relays --> outlets
    end

    subgraph net["Home Network"]
        router["Switch / router (IoT LAN)"]
    end

    main_esp <-->|WiFi| router

    subgraph pot["Tree Pot Module — ×4, one per calamansi tree"]
        pot_esp["M5Stack Unit PoE-P4<br/>(ESP32-P4, wired Ethernet)"]
        temp["DS18B20<br/>root-zone temp"]
        moist["Capacitive<br/>soil moisture"]
        ph["Spear-tip pH probe<br/>soil acidity"]
        pump_drv["Pump driver"]
        heat_relay["120V relay"]
        pump["Water pump"]
        heat_mat["Warming blanket"]

        temp --> pot_esp
        moist --> pot_esp
        ph --> pot_esp
        pot_esp --> pump_drv --> pump
        pot_esp --> heat_relay --> heat_mat
    end

    router <==>|"Ethernet + PoE (power & data)"| pot_esp
```

## Roadmap
Building this iteratively since only a couple of dev boards are wired up at a time — each phase gets flashed and tested on real hardware before moving to the next.

1. **Grow light scheduling** — `src/` has a first pass: 2 relays (configurable up to 4) driving 120V grow-light outlets on a daily on/off schedule (Kconfig-configurable hours/minutes), reusing the WiFi+SNTP time sync proven in the demo. **Status: validated on hardware.**
2. **Tree sensor monitoring** — temperature, moisture, and acidity per calamansi tree, for up to 4 trees (configurable). Sensor hardware now picked (see Hardware below). `pot/`'s toolchain/flash/boot, Ethernet+PoE connectivity (DHCP-assigned IP over the RJ45/PoE port), and the capacitive soil moisture sensor are all **validated on hardware** — moisture is now calibrated to a 0-100% scale (air=dry/0%, submerged=wet/100%, moist soil landing at ~59% in between) and logged alongside raw/mV. DS18B20 (temp) now has a driver too, **validated on hardware** — CRC-checked readings matched an independent thermometer — though its current breadboard wiring intermittently loses the 1-Wire presence pulse (a connection-quality issue, not a driver bug; see Learnings/TODOs). The DFRobot pH sensor isn't purchased yet.
3. **Automatic watering** — trigger a water pump relay when a tree's moisture reading is low.
4. **Root warming** — trigger a relay for a 120V warming blanket when a tree's root-zone temperature is cold.
5. **Remote schedule management** — a web API (`src/components/web_api`, using ESP-IDF's native `esp_http_server` rather than the vendored ESPAsyncWebServer -- see Learnings) on `src/`: `GET /status` (lights/schedule/override state plus a `temperature` object -- the same real, hardware-confirmed DHT11 reading `GET /temperature` returns, embedded so one poll gets both), `GET`/`PUT /schedule` (persisted to NVS), `POST /lights` (manual on/off override, now applied to the relays immediately rather than waiting on `app_main`'s 30s poll -- see Learnings -- and still auto-clears at the next scheduled transition), `POST /resume` (also immediate now), `GET /temperature`, and `POST /ota` for over-the-air firmware pushes. **Fully hardware-validated**, OTA included: `scripts/deploy.sh --ota` builds, pushes, and the device reboots straight into the new `ota_0`/`ota_1` slot (confirmed via boot log -- no more USB needed for routine firmware updates). The `/status` `temperature` field and the `/lights`/`/resume` immediate-apply fix are both code-complete but **not yet hardware-confirmed** as of this writing -- see TODOs.
6. **Pot data API + discovery** — `pot/` now has its own minimal read-only API (`pot/components/pot_api`, sharing `components/http_json` with `src/`'s web_api): `GET /status` reports the real calibrated moisture reading and the now-hardware-confirmed DS18B20 soil_temperature, plus a `ph` stub (`{"available": false, "reason": ...}`) until that sensor has a driver. Both `src/` and `pot/` also get an mDNS responder (`components/mdns_setup`) so each device is reachable as `<hostname>.local` instead of hunting for its DHCP IP, and the same configured name is sent as the DHCP client hostname too. **Underlying sensors validated; the API/mDNS themselves haven't been separately exercised over HTTP yet** -- see TODOs. The eventual plan is Home Assistant polling each device's REST endpoint directly (RESTful Sensor integration) rather than a central aggregator service -- see chat history for the full reasoning.

## TODOs
* fully isolate ESP32 from relay/mains side (see [Learnings](#learnings))
* flash + confirm `pot/`'s new `GET /status` and mDNS responder on real hardware (both code-complete, untested as of this writing)
* confirm the Pi can actually reach the component registry (components.espressif.com) to fetch the new `espressif/mdns` managed dependency on first build -- it's only ever been reached *from* over the LAN so far, general internet access from it is unconfirmed
* set a unique `WC_MDNS_HOSTNAME` (e.g. pot-1/pot-2/pot-3/pot-4) via `idf.py menuconfig` before flashing each physical pot module -- there's no automatic per-chip naming, and the repo-committed default is intentionally the same generic placeholder for all of them
* swap the `/status` `ph` stub in `pot/components/pot_api` for a real reading once that sensor has a driver
* DS18B20 is currently wired on a breadboard and intermittently loses the 1-Wire presence pulse -- move to a soldered/crimped connection (or at least shorter, firmer jumpers) before trusting it unattended; the driver's readings are confirmed accurate when the connection holds, so this looks like a wiring-quality issue, not a driver bug
* confirm POST /lights' auto-clear actually fires at the next scheduled transition (not just that the override takes effect)
* flash + confirm on real hardware: `GET /status`'s new `temperature` field, and that `POST /lights`/`POST /resume` now flip the relays immediately instead of only after `app_main`'s next ~30s poll (see Learnings for why the delay looked like the override silently not working)
* verify the Unit PoE-P4's Hat2-Bus pin mapping in `hardware_bom.md` against the schematic — RMII/Ethernet, GPIO19 (moisture), and GPIO20 (DS18B20) are now all confirmed correct in practice (link-up/DHCP, moisture readings that respond to wet vs. dry, and DS18B20 readings matching an independent thermometer), but the remaining Hat2-Bus pins earmarked for pH/relays are still just sourced from M5Stack's docs page, not cross-checked against the schematic
* re-check the moisture calibration bounds (`WC_POT_MOISTURE_RAW_DRY`/`_WET` in `pot/main/Kconfig.projbuild`) once this sensor's actually been through a real dry-out cycle in the pot, not just air/water -- adjust if bone-dry soil reads outside the current air-calibrated 0% bound
* validate one Unit PoE-P4 node end-to-end at the sensors stage before wiring up the other 3
* pilot the recommended soil pH sensor on one tree before buying 4 more at ~$99 each (see `hardware_bom.md`)
* add a voltage divider for the pH sensor's 0–4V output before wiring to the ESP32 ADC (max 3.3V input)
* water pump relay + plumbing
* warming blanket relay + wiring
* housing for esp32s and sensors?
  * electrical box?
  * 3D print???
  * lots of electrical tape????
  * waterproof enclosures specifically for the 4 pot modules (near soil/water)
* think about water management / flooding

## Learnings
* GPIO silkscreen labels on this board match the actual GPIO numbers 1:1 (e.g. the pin printed "D25" is GPIO25) — confirmed by watching a multimeter toggle in sync with the serial log while the firmware ran. An earlier comment assuming an off-by-one ("GPIO is n-1") was wrong.
* The relay module needs 5V on VCC to power the coil driver. Pulling the VCC/JD-VCC jumper to give the coil its own dedicated supply works, but the module only has one shared GND pin (no separate GND for JD-VCC) — that dedicated supply's ground still has to tie into the same ground as the ESP32/Pi/module, or the coil has no return path. Misleading failure mode: the opto-isolator LED still lights even when the coil circuit is broken this way. Keeping the jumper in place is the simplest correct wiring unless true isolation gets implemented (see TODO above).
* `esp_netif_sntp_start()` only kicks off SNTP syncing in the background -- it does not block. `wifi_time_init()` was returning immediately after starting it, so the very first schedule check in `app_main()` ran against the unsynced post-boot clock (epoch 0 UTC == Dec 31 1969 19:00:00 in EST) a good 5-8 seconds before the real sync callback fired, logging a wrong decision (and briefly actuating the wrong relay state, if the real and unsynced times happened to disagree on ON/OFF). Fixed by having `wifi_time_init()` call `esp_netif_sntp_sync_wait()` and actually block (up to a 15s timeout) until the first sync completes before returning.
* The relay is active-LOW: driving IN LOW energizes it (COM switches NC → NO); HIGH or floating at boot leaves it de-energized. The firmware's "ON"/"OFF" log labels are currently inverted relative to this.
* DHT11 only measures ambient air temperature/humidity — it doesn't substitute for root-zone soil temperature or soil moisture, both of which need their own per-tree sensors (DS18B20 and a capacitive moisture sensor, respectively).
* The Unit PoE-P4 (ESP32-P4) has no USB-UART bridge chip — its OTG/firmware-download USB-C port uses the chip's native USB-Serial/JTAG, which Linux exposes as `/dev/ttyACM0`, not `/dev/ttyUSBx` like the CP2102/CH340-based ESP32 boards. `scripts/deploy.sh --pot` defaults to `ttyACM0` for this reason.
* If a board powers on (status LED lit) but nothing shows up under `ls /dev/ttyUSB* /dev/ttyACM*` at all, suspect a charge-only USB-C cable before anything else — some cables (especially ones bundled for power banks) carry power but no data lines. This was the actual cause the first time the pot module "wasn't detected."
* `pot/`'s esp32p4 build defaults to assuming 2MB flash unless `CONFIG_ESPTOOLPY_FLASHSIZE_16MB` is set, even though the board has 16MB — harmless for a small binary but worth setting correctly up front (now in `pot/sdkconfig.defaults`).
* Ethernet on `pot/` worked first try using the esp32p4 EMAC pin defaults ESP-IDF itself ships (`ETH_ESP32_EMAC_DEFAULT_CONFIG()`) plus the generic example's default PHY address (1) — link up, DHCP-assigned IP, all confirmed on hardware. Nice case of two independent sources (M5Stack's docs + ESP-IDF's own defaults) agreeing before ever touching real hardware.
* `idf.py set-target <target>` always runs a `fullclean` first (wiping `sdkconfig` and the whole build cache), even if the target isn't actually changing. `scripts/deploy.sh` now checks the existing `sdkconfig` and only calls `set-target` when the target actually differs — otherwise every single deploy was silently forcing a full rebuild, `--flash-only` included.
* ESP-IDF's modern ADC API (`esp_adc` component, `adc_oneshot_*`) has an `adc_oneshot_io_to_channel(io_num, &unit, &channel)` helper that resolves a plain GPIO number to its ADC unit/channel — handy for making the sensor GPIO a Kconfig option (`WC_POT_MOISTURE_ADC_GPIO`) instead of hardcoding a channel enum. On esp32p4, ADC1 covers GPIO16–23 and ADC2 covers GPIO49–54 (`soc/adc_channel.h`); the Hat2-Bus header's GPIO19–23 all fall in ADC1's range, which is presumably not a coincidence.
* First attempt at wiring the moisture sensor to GPIO19 actually had its signal line on the Hat2-Bus header's GND/3.3V pins instead (misread the silkscreen) — the giveaway in the serial log was a raw ADC reading pegged at the exact max (4095) with zero sample-to-sample jitter, plus a calibrated mV figure (3949) that exceeds the ADC's real 3.3V ceiling. A genuinely floating or sensor-driven pin almost always shows at least a little noise; a reading that's both perfectly constant *and* physically impossible is a strong sign the pin is tied directly to a rail, not wired to the sensor at all. Worth remembering for the pH sensor's wiring later.
* Calibrated the moisture sensor using air (driest, raw≈2780-2834) and fully-submerged-in-water (wettest, raw≈1461-1495) as the two endpoints, rather than air + bone-dry soil — the sensor can't actually distinguish "no medium" from "bone-dry medium" since both have near-identical dielectric properties, so air is the standard "dry" reference point for this sensor type, not just a stand-in for it. Moist potting soil measured ~2000-2024 raw, landing at ~59% on this calibration -- a sane mid-range result.
* Adding a new Kconfig option (`Kconfig.projbuild`) doesn't reliably trigger ESP-IDF's own config regeneration on the next `idf.py build` here -- the build kept compiling against a stale `sdkconfig.h` missing the new `CONFIG_*` define, surfacing as an "undeclared identifier" compile error nowhere near the actual cause. Likely rsync-preserved mtimes confusing the Pi's mtime-based rebuild check. `scripts/deploy.sh` now always runs `idf.py reconfigure` before `idf.py build` (cheap, and unlike `set-target` it doesn't fullclean or touch existing sdkconfig values) so this can't silently recur.
* The vendored ESPAsyncWebServer (Arduino-core) was never actually a good fit for the web API: `src/` is a plain ESP-IDF project (idf_component_register, Kconfig, no Arduino framework at all), and ESPAsyncWebServer needs the Arduino core underneath it -- pulling that in would mean running two different build frameworks side by side for one small HTTP server. Used ESP-IDF's own native `esp_http_server` component instead (already vendored as part of IDF itself, no extra dependency), which fits the existing component layout directly. The vendored ESPAsyncWebServer checkout is now unused.
* Switching `src/`'s partition table to `CONFIG_PARTITION_TABLE_TWO_OTA` (needed for `/ota`) gives three 1MB app slots (`factory`, `ota_0`, `ota_1`) instead of the single 1MB `factory`-only slot the default table had -- this also meant setting `CONFIG_ESPTOOLPY_FLASHSIZE_4MB` explicitly for the first time on `src/`, since the three slots together (3MB+) don't fit the default 2MB assumption at all (an immediate build-time error, unlike the cosmetic under-report the same missing setting caused on `pot/`). Changing the partition table wipes whatever's currently flashed, so this needs one more USB reflash before `/ota` pushes can be used at all.
* That first USB reflash *reported* success but the board's actual on-chip partition table never changed -- `sdkconfig.defaults` only seeds an option that `sdkconfig` doesn't already have a value for; it never overrides one that's already explicitly set there. The Pi's `sdkconfig` is deliberately excluded from `deploy.sh`'s rsync (so Pi-local state like the WiFi password set via menuconfig survives across deploys), but that same persistence meant it already had old explicit values for the partition table and flash size from before those options existed in `sdkconfig.defaults` at all -- so the new values were silently ignored, `idf.py reconfigure` and a full rebuild notwithstanding. Confirmed directly from a boot log still showing the old single-`factory` partition table and 2MB flash size. Compounding it, `/ota`'s 500 response (no OTA partition found) went unnoticed because the old `curl -X POST ... && echo` in `deploy.sh` didn't check the HTTP status at all -- a failed push looked identical to a successful one. `deploy.sh` now strips the specific stale `CONFIG_PARTITION_TABLE_*`/`CONFIG_ESPTOOLPY_FLASHSIZE*` keys from `sdkconfig` before every reconfigure (so they always regenerate fresh from the current `sdkconfig.defaults`, without touching anything else Pi-local) and uses `curl --fail` so a bad push stops the script with a real error. Also switched the binary-to-push lookup from `ls build/*.bin | head -1` to reading `app_bin` out of `build/project_description.json` -- a two-OTA partition table also produces a top-level `build/ota_data_initial.bin`, which sorts alphabetically before this project's app binary and could've been the thing silently pushed instead.
* The fix for the above shipped broken too: the `sed`/`if [ -f sdkconfig ]` strip was written as a plain local shell check sitting next to the `REMOTE_CMDS` string construction in `deploy.sh`, rather than appended into `REMOTE_CMDS` itself -- so it checked for a file called `sdkconfig` in whatever directory the script was invoked from (on the dev machine, not the Pi), found nothing, and silently did nothing. Confirmed by a second deploy still showing the stale single-`factory` 2MB config. Anything meant to change the Pi's state has to be textually inside the `REMOTE_CMDS` string (so it runs over ssh), not just physically near it in the script. After moving the strip into `REMOTE_CMDS`, the next USB flash correctly produced the `factory`/`ota_0`/`ota_1` partition table at 4MB flash size.
* Wrote `src/components/dht11` as a direct bit-banged single-wire driver (GPIO configured `GPIO_MODE_INPUT_OUTPUT_OD`, no library) rather than reaching for a vendored one, since the protocol is small and fixed: an 18ms host-driven low start pulse, an 80us/80us handshake, then 40 bits each encoded as a fixed-length low phase followed by a high phase whose duration (~26-28us vs ~70us) is the bit. The handshake-and-bit-read portion runs with interrupts disabled on the core (`portDISABLE_INTERRUPTS`/`portENABLE_INTERRUPTS`) since FreeRTOS tick/WiFi preemption during a microsecond-timed busy-wait would misread bits -- a few ms per read, and only on-demand (`GET /temperature` triggers a read directly; results are cached for 2s per the datasheet's own minimum-interval guidance, so repeated requests don't hammer the bus). Confirmed on hardware: first real reading came back 21°C / 62% humidity, a sane room-temperature result. `GET /temperature` also reports `temperature_f` alongside `temperature_c` (plain conversion, no separate calibration -- there's only one sensor reading to convert).
* Confirmed the full OTA round trip on hardware: `scripts/deploy.sh --ota` built, pushed over HTTP, and the device rebooted itself straight into the new binary -- boot log shows `Loaded app from partition at offset 0x110000` (the `ota_0` slot) instead of `0x10000` (`factory`), with a fresh ELF SHA256 and WiFi/SNTP/web API/relay-schedule all coming up normally afterward. Routine firmware updates no longer need the box opened or a USB cable at all.
* Designed the manual override (`POST /lights`) to auto-clear itself at the next scheduled transition rather than requiring an explicit "resume" call every time -- `light_state` remembers what the schedule's own on/off decision was at the moment the override was set, and the main loop's next poll compares against that baseline each time; the moment the schedule's decision changes from that baseline, the override is dropped and the real schedule takes back over. Means a manual override can never get silently stuck forever if you forget about it.

* Factored the generic JSON-response/body-read helpers out of `src/components/web_api` into a new shared component, `components/http_json` -- the only parts of that component that were never actually about grow lights, just "this is a JSON-over-HTTP endpoint" plumbing. Lives outside both `src/` and `pot/`'s own component trees and is pulled into each via `EXTRA_COMPONENT_DIRS` (set before `include(project.cmake)` in each project's top-level `CMakeLists.txt` -- it has to be set before that include runs, since that's when the component search happens). `pot/`'s new `pot_api` component uses the same helpers for its own `/status` endpoint, rather than copy-pasting `web_api.c`'s send/read functions a second time.
* Promoted `pot/`'s moisture sensor driver from a file living directly in `pot/main/` into its own component (`pot/components/moisture_sensor`), mirroring how `src/`'s DHT11 driver is its own component rather than living in `src/main/`. Needed so `pot_api` (a separate component) can depend on it directly -- a component can't depend on `main` (dependencies only flow the other way), so the sensor driver had to move out of `main` first.
* mDNS moved out of ESP-IDF core into a separately-versioned package (`espressif/mdns`) as of IDF v5.0, fetched by the component manager rather than vendored in-tree -- added via a plain `dependencies:` entry in `components/mdns_setup/idf_component.yml` (same mechanism `pot/main` and `src/main` already use for `protocol_examples_common`, just pointed at a registry package instead of a local path). First build after this change will need the Pi to reach `components.espressif.com` over the internet to actually fetch it -- unconfirmed as of this writing, since that machine has so far only ever been reached *from*, not observed making outbound requests of its own.
* Standard mDNS can only ever resolve `<hostname>.local` -- a single label, no extra subdomain levels -- so a per-device mDNS/DHCP-hostname Kconfig option (`WC_MDNS_HOSTNAME`) only sets that one label; anything a home network's own DNS/DHCP setup does beyond that (e.g. appending a private search domain to DHCP-advertised hostnames) happens entirely on the network side, invisible to and uninvolved with this firmware. Generalized the existing WiFi-credentials pattern (`CONFIG_EXAMPLE_WIFI_SSID`/`_PASSWORD` default to `"CHANGEME"` in the tracked `sdkconfig.defaults`; the real values only ever go in the gitignored, device-local `sdkconfig` via `idf.py menuconfig`) to this new option too, specifically so a real/personal hostname never lands in git history -- same mechanism, same reasoning, now documented in both options' Kconfig help text.
* Confirmed the DS18B20 driver on hardware: CRC-validated scratchpad reads returned temperatures that matched an independent thermometer. The current breadboard wiring intermittently loses the 1-Wire presence pulse (`ds18b20_read()` returning `ESP_ERR_NOT_FOUND`) -- a breadboard's contact resistance and stray capacitance are a believable culprit for a protocol this timing-sensitive (a 480us reset pulse with only a 60-240us window for the presence pulse leaves little margin for a flaky connection to eat into). Given that readings which do come through are accurate, this looks like a wiring-quality issue, not a driver bug -- worth a soldered/crimped connection before trusting this probe unattended.
* Diagnosed a report that `POST /lights` wasn't turning the grow lights off (schedule had them on, an override to turn them off appeared to do nothing, on both the dev and production boards). Nothing in `light_state`/`light_schedule`'s override-resolution logic itself was wrong on inspection -- `light_state_resolve()` correctly returns the override's desired state until the schedule's own decision changes. The actual gap: the HTTP handlers only ever wrote to that shared state; the only place that ever turned the written decision into an actual relay write was `app_main`'s own loop, polling once every `POLL_INTERVAL_MS` (30s) -- so a `POST /lights` could take up to 30 seconds to visibly do anything, and checking sooner than that would look exactly like "it didn't work." Fixed by factoring the loop's "resolve + write the relays + record actual state" step into `apply_resolved_light_state()` (`web_api.c`) and calling it from `/lights` and `/resume` directly, so the relays flip the instant the request is handled; `app_main`'s loop still runs the same way and now mostly just re-confirms state the HTTP handler already applied, catching the schedule-only transitions that happen with no request involved. Diagnosed from code review alone (no hardware access from here) -- not yet independently confirmed against the actual symptom, see TODOs.

## Hardware
Full itemized parts list with quantities, costs, and purchase links lives in [`hardware_bom.md`](hardware_bom.md), kept up to date as decisions get made. Summary:

### Development / Prototype BOM
* LAFVIN ESP32 basic starter kit (ESP32 dev board, dual relay module, breadboard, jumper wires) — owned
* Breadboard power supply module — owned
* DHT11 temperature/humidity sensor — owned (×1, ambient air near the light fixture)
* Raspberry Pi ("watering-can") — used to flash/monitor the ESP32 over USB
* 1× capacitive soil moisture sensor (v2.0.0) — owned, wired into `pot/` via ADC
* 1× DS18B20 waterproof probe (DROK) — owned, driver validated on hardware; current breadboard wiring needs a more reliable connection (see Learnings)
* Still needed to prototype phases 2–4: 1× soil pH sensor, 1× small water pump, 1× 120V warming blanket/heat mat

### Production BOM (4 trees + 1 light fixture)
* 1× main ESP32 module (ceiling fixture)
* 1× relay bank for grow lights (2–4 channels)
* 4× pot controller modules — M5Stack Unit PoE-P4 (3 owned, 1 to buy)
* 4× each of: DS18B20 probe, capacitive soil moisture sensor, soil pH sensor, water pump + driver, 120V relay + warming blanket
* Enclosures: 1 for the ceiling module, 4 waterproof enclosures for the pot modules

See [`hardware_bom.md`](hardware_bom.md) for the itemized version with costs and links.

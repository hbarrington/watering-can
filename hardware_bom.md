# Hardware BOM

Kept up to date as parts get picked, ordered, or replaced. Costs are approximate street prices at time of writing (Sep 2026) — verify before ordering. "Status" tracks where each line actually is: **owned**, **needed** (decided, not yet bought), or **pilot** (buy 1 to validate before committing to the full production quantity).

## Development / Prototype BOM
What's needed to get phases 1–4 (see README Roadmap) working on a single tree before scaling to 4.

| Item | Qty | Status | Notes | Link |
|---|---|---|---|---|
| ESP32 dev board (LAFVIN basic starter kit) | 1+ | owned | Kit also includes the dual relay module, breadboard, jumper wires, and misc basic components used in `samples/relay-demo`. | [Amazon](https://www.amazon.com/LAFVIN-Starter-Development-Tutorial-Compatible/dp/B0BVZBTP8V) |
| ESP32 dev board (grow-light controller) | 1 | owned | Dedicated board for the `src/` grow-light module, separate from the LAFVIN kit's board (which stays with `samples/relay-demo`). Same ESP-WROOM-32 chip family and 38-pin layout as the LAFVIN board — no `src/` code or Kconfig changes needed. USB-C/CP2102, dual-core WiFi+BT, comes with a 38-pin breakout/expansion base. | [Amazon](https://www.amazon.com/dp/B0FCRXJ32K) |
| Breadboard power supply module | 1 | owned | Used as the dedicated 5V source for the relay's VCC/JD-VCC when isolating relay power from logic power (see main README Learnings). | [Amazon](https://www.amazon.com/dp/B0BP9V6WXX) |
| DHT11 temp/humidity sensor | 1 | owned | Ambient air only — see main README Learnings for why this doesn't cover root-zone temp or soil moisture. | — |
| Raspberry Pi ("watering-can" on the network) | 1 | owned | USB-attached to the ESP32; used to flash and monitor, not part of the running system. | — |
| M5Stack Unit PoE-P4 (pilot pot node) | 1 (of 3 owned; 1 more to buy for the 4th tree) | owned | The sensors below wire into this, not the main ESP32 — it's the actual pot-module hardware. `pot/` firmware boots, flashes, and connects over Ethernet/PoE (all validated on hardware); first sensor (capacitive moisture, via ADC) now reading and logging on hardware too. See the Production BOM row and pin table below for full specs. | [M5Stack](https://shop.m5stack.com/products/unit-poe-with-esp32-p4) |
| DS18B20 waterproof temperature probe (DROK) | 1 | owned | Root-zone/soil temperature, one per tree in production. Digital (OneWire), no calibration needed. Comes with 4.7kΩ pull-up resistors (required for the OneWire data line). | [Amazon](https://www.amazon.com/dp/B0FLDRS94H) |
| Capacitive soil moisture sensor (v2.0.0) | 1 | owned | Analog, 3.3–5.5V. The **capacitive** kind, not the cheap two-prong resistive probes — resistive probes corrode within months of continuous soil contact. Wired into `pot/` via one-shot ADC on GPIO19 (Hat2-Bus header, Kconfig-configurable); raw/mV logged over serial, not yet calibrated to a dry/wet %% scale. ~$2–8 each, usually cheaper in multi-packs. | [DIYables](https://diyables.io/products/capacitive-soil-moisture-sensor-module) |
| Soil pH sensor — DFRobot Gravity Analog Spear Tip pH Kit (SEN0249) | 1 | pilot | See "Sensor recommendation" below. $99 — pilot on one tree before buying 3 more. | [DFRobot](https://www.dfrobot.com/product-1668.html) |
| Automatic irrigation DIY kit (ALMOCN) | 1 | owned | **Replaces** the earlier single-pump kit (B093V62VXD, returned). Kit includes 4x capacitive soil moisture sensors, 4x 1-channel 5V relay modules, 4x small DC water pumps, and 4x 1m vinyl tubing -- only the pumps + tubing are in use here now (the project's own DIYables capacitive sensor and DS18B20 already cover moisture/temp per pot, and the 4 bundled relay modules are now spare/unused -- see the Relay bank row below for why the pump relay was standardized on the Adafruit FeatherWing instead). **Decided**: the pump's switched side draws its 5V directly from the Hat2-Bus rail (pin 15) rather than a separate dedicated supply -- simpler wiring, traded off against the motor noise/inrush risk a separate supply would have isolated (see main README Learnings), mitigated with the decoupling capacitor below; this is about the pump motor's own circuit through the relay's switched contacts and is unaffected by which relay module drives it. Still needs a flyback diode across each pump's DC terminals (motor back-EMF protection) regardless of relay choice. See `docs/wiring/pump-wiring.svg` for the full pump circuit (not yet a Kconfig option for the GPIO). | [Amazon](https://www.amazon.com/ALMOCN-Automatic-Irrigation-Capacitive-Detection/dp/B09BMVS366) |
| 120V warming blanket / seedling heat mat | 1 | **owned** | Installed on pot-2 and, as of 2026-12-09, switched by its relay under `heat_control` (before that it ran straight off mains with no thermostat or cutoff). Amazon's own listing wasn't fetchable (robots-blocked), but every other 48x20in mat found at this exact size (Hydrofarm, iPower, Seedfactor, growershouse, simplyhydro) specs out identically: 107W / 0.9A / 120V, UL/ETL listed, no built-in thermostat, rated for a 10-20F rise above ambient in the typical thin-tray use case. This pot's thermal mass is considerably larger than a 1020 tray, so expect a smaller realized rise -- see main README Learnings for the updated thermal estimate using this real wattage. Closed-loop control (`pot/components/heat_control`) is wired and running on pot-2; its first real control test started 2026-12-09. Pair with the decoupling capacitor below when wiring the relay -- its coil switching shares the pot's 3V3 rail with the ADC-based moisture sensor. | [Amazon](https://www.amazon.com/dp/B0DN1R7RT3) |
| Decoupling capacitors (relay switching noise) | 3 sets per pot (heat relay coil on pin 13/3V3, pump relay coil on pin 13/3V3, pump motor on pin 15/5V) | **installed on pot-2** (2026-12-09) | Each set: a 0.1uF ceramic (high-frequency bypass) + a ~470uF electrolytic (bulk/inrush buffering), both rated >=16V, placed right at its own power pins -- not back at the Hat2-Bus header (see main README Learnings). Now 3 sets, not 2: both relays are Adafruit Power Relay FeatherWings with a 3.3V-native coil (see Relay bank row below), so the pump relay's coil-switching noise now lands on pin 13/3V3 -- the same rail as the heat relay's existing coil cap and the moisture sensor's ADC -- as a *separate* concern from the pump motor's own inrush/noise, which still lands on pin 15/5V via the relay's switched side (see the ALMOCN row above and `docs/wiring/pump-wiring.svg`) and keeps its own cap there. The pump-motor cap on pin 15 is load-bearing, not just cheap insurance, since the motor shares that rail directly with no separate supply; the two pin-13 coil caps are comparatively minor (switching transients only, no motor) but protect the moisture sensor's ADC reading from the same kind of noise. These are generic, commonly-stocked values rather than anything exotic -- sold as assortment kits more often than single parts; e.g. a [ceramic assortment kit](https://makerselectronics.com/product/ceramic-capacitor-kit-0-1-10uf-500-pcs/) and an [electrolytic assortment kit spanning 0.1-470uF](https://besomi.com/jo_en/pccx0001-200pcs-electrolytic-capacitor-kit-assortment-box-15-values-capacitor-range-0-1uf-to-470uf.html) both cover these values among others -- verify pricing/availability/shipping before ordering, same as every other line here. | [Ceramic kit](https://makerselectronics.com/product/ceramic-capacitor-kit-0-1-10uf-500-pcs/) / [Electrolytic kit](https://besomi.com/jo_en/pccx0001-200pcs-electrolytic-capacitor-kit-assortment-box-15-values-capacitor-range-0-1uf-to-470uf.html) |
| Flyback diode (pump motor back-EMF) | 1 per pot | **installed on pot-2** (2026-12-09) | 1N4007 (general-purpose, 1A/1000V) or 1N5819 (Schottky, 1A/40V, faster recovery) -- either is far more than this 130-220mA pump needs. Soldered directly across the pump motor's own + / - leads, on the switched side of the relay (NO -> pump +), **stripe/cathode toward +**, anode toward -. Reversed, it shorts the pump supply the moment the relay closes, so check orientation before powering on. **Not a substitute for the pin-15 decoupling cap, or vice versa**: that cap sits on the supply side (pin 15 -> relay COM), so when the relay opens it's disconnected from the motor at the exact moment the back-EMF spike happens -- the spike would arc across the opening contacts instead. The diode gives that collapsing motor current a local loop to die out in. Moving the 470uF cap to the motor side instead would absorb the spike but dump a discharged-capacitor inrush through the contacts and onto the shared 5V rail on every relay close. So the cap handles the rail, the diode handles switch-off. Already drawn in `docs/wiring/pump-wiring.svg`. Cheap, commonly stocked, usually sold in multi-packs. | — |

## Production BOM (4 trees + 1 light fixture)
Quantities assume the full build-out described in the System Diagram: 1 main module in the ceiling fixture, 4 independent pot modules.

**Relay tally**: 10 relays total in production, all Adafruit Power Relay FeatherWings now that the pump relay has been standardized on the same part as the warming-pad relay (they're guaranteed to work, unlike the ALMOCN kit's bundled module -- see the Relay bank row below) -- 2 per pot (1 for the warming-pad relay + 1 for the pump) x 4 pots = 8, plus the grow-light bank's 2 currently-wired FeatherWing channels = 10. 5 owned, 5 more to buy (previously only 1 more, before the pump relay moved off the ALMOCN-kit module). (Dev/pilot stage: 2 for the single pilot pot + 2 for the dev grow-light board's own wired channels = 4, not 3 -- the dev grow-light board already has both GPIO25 and GPIO26 wired and confirmed, same as production, so it was corrected up rather than rounded down.)

| Item | Qty | Notes |
|---|---|---|
| Main ESP32 module (ceiling fixture) | 1 | Runs the grow-light schedule. Dedicated 38-pin ESP-WROOM-32 board ordered (see Dev BOM) — stays on WiFi (`src/`), it's not in the wired-Ethernet run. |
| Relay bank for grow lights | 1 (2 ch, confirmed in use) | **Owned**: 5x [Adafruit Power Relay FeatherWing](https://learn.adafruit.com/adafruit-power-relay-featherwing/overview) ($9.95 ea, single-channel each, 10A@120VAC/5A@240VAC resistive, 3.3V-native coil -- see chat history for why this replaces the 5V-threshold Songle module that caused the grow-light relay bug). `CONFIG_WC_NUM_LIGHT_RELAYS` stays at its current 2 (GPIO25/GPIO26, both wired and confirmed on hardware) -- no plan to grow to 4 right now. The water pump now draws from this same pool too: the pump relay has been switched from the ALMOCN kit's bundled 1-channel 5V module to this same FeatherWing part (see the pump row in the Production BOM below), since the FeatherWing is guaranteed to work and standardizing on one relay part everywhere avoids maintaining two different wiring/polarity stories. So all 10 needed FeatherWings break down as: 2 for grow lights (in use) + 4 for the pot warming-pad relays + 4 for the pot pump relays, 1 each (see Production BOM rows below) = 10 total, 5 owned, 5 more to buy. Each board needs a solder jumper bridged to pick its control pin and direct wires to 3.3V/GND/signal rather than stacking on an actual Feather. Both the dev and production grow-light boards are now wired to one of these -- but the firmware's `WC_RELAY_ACTIVE_LOW` Kconfig option still defaulted to the old active-low LAFVIN/Songle assumption, inverting every desired state until each board's locally-flashed `sdkconfig` gets that flag reflashed to `n` (see main README Learnings/TODOs). |
| Pot controller module — M5Stack Unit PoE-P4 | 4 (3 owned, 1 to buy) | ESP32-P4 (RISC-V, 360MHz dual-core, 16MB flash, 32MB PSRAM), wired 10/100 Ethernet via onboard IP101GRI PHY, powered over the same cable via 802.3at PoE (6W budget — plenty for the sensors + relay-coil logic here, mains power for the pump/heat mat itself comes from their own 120V circuits, not PoE). No WiFi/BT on this chip. $21.50 each. One HY2.0-4P Grove port plus a 16-pin "Hat2-Bus" GPIO header — see the pin table below. Different chip family from the main module's ESP32: firmware lives in `pot/` as its own `idf.py set-target esp32p4` project (bring-up build flashed and booting on hardware); plan to share components with `src/` rather than duplicate. |
| DS18B20 waterproof probe | 4 | One per pot, root-zone temperature. |
| Capacitive soil moisture sensor | 4 | One per pot. |
| Soil pH sensor (DFRobot SEN0249 or equivalent) | 4 | Only buy the remaining 3 once the pilot unit proves out — see Sensor recommendation. |
| Water pump + relay driver | 4 | One per pot, unless a shared-pump/per-pot-valve design is chosen instead (open question -- plumbing not yet designed). **Decided**: the ALMOCN kit's bundled pump + tubing per pump (see Dev BOM row) -- 1 of 4 on hand from the kit purchased, need 3 more kits or pumps/tubing sourced separately for the remaining pots. Measured flow rate on the one pump in hand: 2 qt in 79s (~24 mL/s nominal, sized conservatively at 20 mL/s in firmware to allow for the noted power variance -- see `WC_POT_WATER_PULSE_DURATION_S`/`WC_POT_WATER_MAX_ON_TIME_S_PER_WINDOW` in `pot/main/Kconfig.projbuild`); worth re-measuring each additional pump individually, since output can vary pump-to-pump and the controller currently assumes one shared flow-rate constant. **Decided**: the relay is now an Adafruit Power Relay FeatherWing (same part as the warming-pad relay), not the ALMOCN kit's bundled module -- see the Relay bank row above for the full relay tally and rationale. Pump motor power still comes from the Hat2-Bus 5V rail directly (not a separate supply) -- see `docs/wiring/pump-wiring.svg` and the decoupling capacitor row below. |
| 120V relay + warming blanket | 4 | One per pot. **Decided**: Adafruit Power Relay FeatherWing (same part as the grow-light relay bank, and now also the same part as the pump relay below) -- see the Relay bank row above for the full relay tally (10 total needed, 5 owned, 5 more to buy, shared across grow lights, warming-pad relays, and pump relays); `pot/`'s `WC_POT_HEAT_RELAY_ACTIVE_LOW` Kconfig option already defaults to active-HIGH to match it, so this doesn't repeat the grow-light controller's WC_RELAY_ACTIVE_LOW saga. |
| Decoupling capacitors (relay switching noise) | 12 sets (3 per pot x 4 pots -- see Dev BOM row) | Same spec as the Dev BOM row: 0.1uF ceramic + ~470uF electrolytic per set, placed at its own power pins. The 4 pump-motor caps (pin 15/5V) are load-bearing (pump motor shares the Hat2-Bus 5V rail, no separate supply); the 4 heat-relay-coil caps and 4 pump-relay-coil caps (both pin 13/3V3, now that both relays are 3.3V-native FeatherWings) protect the moisture sensor's ADC reading from coil-switching noise on the shared 3V3 rail. |
| Flyback diode (pump motor back-EMF) | 4 (1 per pot) | 1N4007 or 1N5819, across each pump motor's leads, cathode toward + -- see the Dev BOM row for placement and why the decoupling caps don't cover it. |
| Waterproof enclosure | 4 | For the pot modules — they're living next to soil and a water source. |
| Enclosure | 1 | For the main module, sized to fit in/near the ceiling light fixture. |

## Unit PoE-P4 pin mapping (for wiring sensors/relays)

Pulled from [M5Stack's docs page](https://docs.m5stack.com/en/unit/Unit_PoE-P4) (the GPIO
table below), cross-checked on the USB-C port assignment via a second source
([CNX Software](https://www.cnx-software.com/2026/02/27/m5stack-unit-poe-p4-a-tiny-poe-powered-esp32-p4-development-kit-with-mipi-dsi-csi-and-usb-c-connectors/)).

**Update (confirmed on hardware):** the Ethernet pins (MDC/MDIO/PHY-reset/RMII
data+clock) and the PHY address are all now validated end-to-end on a real
Unit PoE-P4 — `pot/` gets link-up and a DHCP-assigned IP over the RJ45/PoE
port on the first try. These pins were also independently corroborated
ahead of time by ESP-IDF's own `ETH_ESP32_EMAC_DEFAULT_CONFIG()` for
`esp32p4` (`components/esp_eth/include/esp_eth_mac_esp.h`) and the matching
Kconfig defaults in `protocol_examples_common`, which hardcode the same pin
numbers — worth noting since that cross-check caught no surprises once it
hit real hardware. The Hat2-Bus/Grove pins below remain sourced from
M5Stack's docs only, not yet confirmed — still worth verifying before
wiring sensors to them.

Ethernet (RMII, wired to the onboard IP101GRI PHY — not available for other use):

| Function | GPIO |
|---|---|
| MDC (SMI) | 31 |
| MDIO (SMI) | 52 |
| PHY reset | 51 |
| RX valid | 28 |
| RX data 0 | 29 |
| RX data 1 | 30 |
| TX data 0 | 34 |
| TX data 1 | 35 |
| TX enable | 49 |
| Reference clock | 50 |

HY2.0-4P Grove port (available for I2C sensors):

| Signal | GPIO |
|---|---|
| SDA | 53 |
| SCL | 54 |
| GND | — |
| 5V | — |

Hat2-Bus 16-pin header -- full pin-by-pin layout now pulled from M5Stack's docs page (left/right columns as printed there; still only G19/G20 confirmed on real hardware, rest unconfirmed against the physical silkscreen):

| Pin | Left | Right |
|---|---|---|
| 1 / 2 | GND | G44 |
| 3 / 4 | 5V | G43 |
| 5 / 6 | G21 | G42 |
| 7 / 8 | G20 | G41 |
| 9 / 10 | G19 | G40 |
| 11 / 12 | NC | G39 |
| 13 / 14 | 3V3 | G23 |
| 15 / 16 | 5V | G22 |

Assignments so far: G19 = moisture ADC (`WC_POT_MOISTURE_ADC_GPIO`, confirmed on hardware), G20 = DS18B20 1-Wire (`WC_POT_DS18B20_GPIO`, confirmed on hardware), G21 = warming-pad relay control (`WC_POT_HEAT_RELAY_GPIO`, confirmed on hardware 2026-12-09), G22 = pump relay control (`WC_POT_PUMP_RELAY_GPIO`, confirmed on hardware 2026-12-09). Pin 13's 3V3 now feeds four devices: the moisture sensor, the DS18B20, the warming-pad relay's coil, and -- since the pump relay was standardized on the same 3.3V-native FeatherWing part -- the pump relay's coil too. Still comfortably within the Hat2-Bus's current budget, but worth re-checking before adding any more 3V3 loads. Pin 15's 5V still feeds the pump motor's own switched-side current directly (no separate supply) -- see the decoupling capacitor BOM row and main README Learnings for the tradeoff this accepts. G23 and G39-G44 remain unused, earmarked for the pH sensor and any future expansion.

USB-C ports: one is a Host port (peripherals), the other is the OTG/firmware-download port — **the one to connect to the Pi for flashing**. Confirmed by both sources above; not yet confirmed which physical port is which without checking the board's own silkscreen labels when it's in hand.

## Sensor recommendation: soil acidity (pH)

Recommending the **DFRobot Gravity Analog Spear Tip pH Sensor/Meter Kit (SEN0249)**:
- Purpose-built for direct insertion into soil (stainless spear tip), unlike the more common glass-bulb pH probes meant for liquid/hydroponic reservoirs.
- 0–10 pH range, ±0.1 pH (probe) / <±0.2 pH (board) accuracy, analog output.
- **$99** — the most expensive sensor in the system by a wide margin, and probably more precision than a potted calamansi tree strictly needs.
- **Wiring note:** it outputs 0–4.0V, but the ESP32's ADC tops out at 3.3V — needs a resistor voltage divider (or the board's onboard attenuation, if it has one) before wiring to a GPIO, or you'll clip/damage the input at the high end of its range.
- Calamansi (citrus) generally wants slightly acidic soil, roughly pH 6.0–6.5, for reference once readings start coming in.

Given the cost, pilot with **one** unit before buying three more. Soil pH also drifts far more slowly than moisture, so unlike watering, it may not need continuous automated response at all — a $10–15 handheld soil pH meter used for occasional manual spot-checks on the other three trees is a reasonable (much cheaper) fallback if the automated sensor doesn't earn its keep.

Sources:
- [M5Stack Unit PoE-P4](https://shop.m5stack.com/products/unit-poe-with-esp32-p4) / [docs](https://docs.m5stack.com/en/unit/Unit_PoE-P4)
- [DFRobot Gravity Analog Spear Tip pH Sensor/Meter Kit (SEN0249)](https://www.dfrobot.com/product-1668.html)
- [SparkFun Waterproof DS18B20 Temperature Sensor](https://www.sparkfun.com/temperature-sensor-waterproof-ds18b20.html)
- [DIYables Capacitive Soil Moisture Sensor Module](https://diyables.io/products/capacitive-soil-moisture-sensor-module)
- [LAFVIN Basic Starter Kit for ESP32 (Amazon)](https://www.amazon.com/LAFVIN-Starter-Development-Tutorial-Compatible/dp/B0BVZBTP8V)

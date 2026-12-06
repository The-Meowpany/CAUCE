# CAUCE — Frozen Pilot Spec

Technical annex. The funding application carries only Meta and Result
(section 1); everything else is build specification.

## 1. Form (evaluator version)

**Goal:** develop and validate a pilot network of four autonomous
environmental microstations capable of producing hyperlocal, comparable
information on microclimate conditions in Canelones.

**Result:** four calibrated, operating stations generating
environmental records through the pilot period.

## 2. Frozen scope

5 nodes: 4 identical stations + 1 central node (gateway and server) · 1 off-the-shelf ESP32 terminal board per station · 1 data
protocol · 1 calibration scheme · 1 local storage system · 1 LoRa
point-to-point link · 1 central API · 1 microclimate viewer.

Golden rule: **the node never depends on the gateway to measure.**

Purchase rule: parts are ordered once per seller, because a second order
pays the import minimum again. **No station is installed until the
prototype passes acceptance**: the prototype is a full station, so every
sensor type is validated before deployment, and it stays as the spare.

The project's causal chain:
**measure → validate → calibrate → preserve → transmit → compare →
visualize → generate evidence.** No physical intervention is committed
with these funds.

## 3. Frozen architecture

```text
                    ┌───────────────┐
                    │    Sensors    │
                    └───────┬───────┘
                            ↓
                       ┌─────────┐
                       │  ESP32  │
                       └────┬────┘
                            │
               ┌────────────┴────────────┐
               ↓                         ↓
          LittleFS                    microSD
       operational buffer         historical archive
               │                         │
               └────────────┬────────────┘
                            ↓
                          LoRa
                            ↓
                         Gateway
                            ↓
               lora_gateway → POST /v1/sync
                            ↓
                           API
                            ↓
                 Processing engine
                            ↓
                2D schematic microclimate map
                 + uncertainty
```

LittleFS is the operational buffer; microSD is the historical archive.
If the SD fails (mount, write, corruption), the node keeps running on
LittleFS and raises a health flag: no storage failure ever stops
measurement. The gateway aggregates; it is not the source of truth —
the node always keeps its data and the server consolidates.

Project language: "microclimate map (2D schematic with interpolated
field and explicit uncertainty)". Wind: "per-station speed
and direction → interpolated vector field". Volumetric 3D rendering is
discarded by design decision. Anything grander has to
earn its wording with node density first.

## 4. Station (×4 identical)

ESP32-WROOM-32 + RFM95W (SX1276) at 915 MHz (AU915, the Uruguayan band) ·
BME280 (temperature, humidity, pressure) · BH1750 (illuminance — lux, not
solar irradiance) · BPW34 photodiode with transimpedance stage (relative
solar irradiance) · SPS30 (PM1, PM2.5, PM4, PM10) · MH-Z19C (NDIR CO₂,
automatic baseline correction off, zeroed at co-location) · LTR390 (UV
index) · AS3935 (lightning count and distance) · Misol cup anemometer, wind
vane and tipping-bucket rain gauge · capacitive soil moisture probe,
hand-made gypsum block (soil water potential, read with alternating
polarity through an MCP23017 expander) and DS18B20 (soil temperature) ·
leaf wetness board · DS3231 (±2 ppm; NTP > DS3231 > internal hierarchy) ·
microSD 32 GB (CSV archive) · 20 W panel, 12 V 7 Ah battery, PWM charge
controller, DC-DC, fuse, series diode · weatherproof box with cable glands · 915 MHz
antenna · commercial ABS radiation shield + mast (2 m installation
protocol, WMO practice). 21 variables per station. The first station
built is the prototype that has to pass section 8.

The LTR390 replaces the VEML6075, which Vishay discontinued: it gives the
UV index without the separate UVA/UVB reading (`uv_ltr390=1`). The
PMS5003 is the fallback for the SPS30 (`pm_pms5003=1`, drops PM4) if the
SPS30 cannot be bought in time.

Every sensor has a driver in the firmware and a config key that enables
it; the pin map is in `HARDWARE.md`. Drivers are host-tested against
scripted buses and have not yet run on a board. The battery, irradiance, leaf
wetness and soil potential circuits, their limits and the validation status,
including the untested Orange Pi, are in `HARDWARE.md`. Irradiance is a
relative index and leaf wetness is a witness plate.

## 5. Station cost

Prices found on 2026-11-21 and 2026-11-30: AliExpress shipping to Uruguay for the
electronics, local stores for what is heavy or cheaper locally (battery,
panel, pipe, box, antenna), at the BROU selling rate of UYU 41.95: USD
294.39 per station, itemised in the budget document.

## 6. Budget (USD 4,000, Fondo Juventudes en Acción Climática 2026-2027)

| Item | USD |
|---|---|
| 4 identical measuring stations (the first is the prototype; no spare) | 1,178.59 |
| Central node: gateway and server (Orange Pi Zero 3) | 72.45 |
| ESP32 terminal boards, radio adapters, antenna cables, passives | 130.68 |
| Import taxes | 542.15 |
| Parcel delivery | 75.00 |
| Assembly and installation materials | 110.73 |
| Tools and test instruments | 141.25 |
| 3D printer and laminator | 463.79 |
| Supplies: filament, paper, vinyl | 138.13 |
| Six workshops: reusable practice benches and materials | 215.62 |
| Team transport and meals | 197.04 |
| Administrative costs required by El Abrojo | 600.00 |
| Contingency | 134.57 |
| **Project total** | **4,000.00** |

The call caps tools and equipment at 50 % of the project. The stations,
the central node and their components are the project's product, the way
plants are in a garden project, and do not count towards it. The
rules do not state this, so nothing is bought before the fund confirms it. The sponsoring organisation
requires USD 600 of administrative costs, 15 %, the most the call allows;
to fit them the spare station and the paper printer were dropped. Bank and
card fees come out of the contingency. The sponsoring organisation is El Abrojo. Import taxes (USD 542.15 under Decreto 50/2026, 60 % of
each parcel, at least USD 20) sit inside the USD 4,000. The stations are
set up temporarily in school yards and similar places in the municipality
of Canelones to verify that they work, on the same trip as the workshop;
none stays at a school. The six workshops, in summer
schools and similar places, are open and free; participants are invited to join the project and its GitHub
organisation, and get project stickers and an online participation
certificate: they register on the platform made by meowpany after taking
part and sign a paper sheet, and the team checks one against the other.
Guides, signature sheets and stickers are printed outside the project, and the equipment stays with the project after the grant period. Execution runs
until 2027-04-15; the final report is presented on 2027-04-22. The 3D
printer makes brackets, diffusers and workshop pieces; the radiation
shield is bought.
Gypsum blocks are made in-house. No physical interventions line: the
project generates evidence to evaluate measures, it doesn't execute them.

If purchases abroad are not allowed, the same scope is built with parts
sold in Uruguay: no PM, CO₂, UV, lightning, wind direction or irradiance,
printed anemometer and rain gauge, gypsum block read in DC. The firmware
does not change; each sensor is enabled by configuration.

What remains afterwards: hardware, firmware, protocol, data,
calibration methodology, platform.

## 7. Calibration

Two-week co-location of all 4 stations before deployment; individual
`cal_*` coefficients per node and variable; a divergence report.
Reference first: the bench's own reference thermohygrometer, with a
calibration certificate from an accredited laboratory when funding
allows; every instrument the plan relies on is owned, none
borrowed or shared. Until that certificate exists, intercomparison
of the four stations **establishes relative consistency, not absolute bias**,
and the scientific docs must say so (a bias shared by all nodes would be
invisible).
Periodic field re-validation by neighbor comparison; sustained
divergence = maintenance flag, not silent data.

## 8. Prototype acceptance (pass / fail)

| Test | Bar |
|---|---|
| 14-day energy balance | Positive measured daily balance + recorded reserve (design hypothesis ~160 mAh/day; autonomy gets validated, not promised) |
| 14-day co-located wind | Speed bias ≤10 %, direction ±≤5 °, no rain dropouts; else mechanical plan B |
| Multi-rate rain | Several simulated volumes and rates (drizzle, steady, heavy); counts within ±10 % each |
| Hot SD removal | Keeps measuring on LittleFS, health flag, zero resets |
| 48 h dead gateway | Zero losses on resume (watermark + SD + time-reconstruct) |
| T/HR co-location | Post-`cal_*` spread ≤±0.2 °C / ±3 %RH |

## 9. Energy and failure management

Sized for autonomous operation with reserve; validated experimentally
in the field, not on paper. The SPS30 fan and the MH-Z19C lamp (both
on 5 V) are the declared unknowns in the energy budget; the battery
divider reports `battery_voltage` so the balance is measured, not
assumed. Covered failures: SD,
gateway, flaky power, clock drift (DS3231 + later server-side
correction), frozen/disconnected sensor (already handled by the
firmware validation engine).

# Diagnostics build

This branch (`diagnostics`) adds sensors for diagnosing the intermittent
"display lost the scale" problem. It changes no behaviour. The code only
records events and publishes them to Home Assistant, so nothing needs a log
viewer open when the problem happens.

The firmware currently on the device is pinned at the git tag
**`deployed-2026-09-22`** (commit `ce29e92`, built with ESPHome 2026.9.0 on
2026-09-22 16:23). `main` is identical to that tag. See [Reverting](#reverting).

## What it adds

| Entity | Tells you |
|---|---|
| Uptime | Drops to near zero when the ESP32 restarts. If it keeps counting while the scale is lost, the ESP32 didn't crash. |
| Reset Reason | After a restart, why: e.g. `Task watchdog`, `Exception/Panic`, `Brownout`, `Power on`. |
| Free Heap / Largest Free Block | Steadily falling means a memory leak. |
| Max Loop Time | Spikes mean the main loop was blocked (BLE connects block for ~3 s). |
| BLE Disconnects | Count of BLE disconnects since boot. |
| Last BLE Disconnect | Why the last one happened (see below). |
| BLE Scan Active | Whether NimBLE is actually scanning, polled every 30 s. |
| BLE Adverts Seen | Scan results from any device. It only moving means the scan is receiving. |
| Scale Last Seen | Seconds since the scale's advertisement was last seen. |

## Reading an event

1. **Uptime reset** → the ESP32 rebooted. Check **Reset Reason**.
2. **Uptime steady, scale disconnected** → a BLE problem. Check **Last BLE Disconnect**:
   - `0x213 remote user terminated` – the scale hung up (sleep, button, power).
   - `0x208 supervision timeout` – the link went quiet (range, radio contention).
   - `0x216 local host terminated` – the ESP32 ended it.
   - `0x23E failed to establish` – a connect attempt never completed.
3. **Status stuck on "Scanning" with the scale on:**
   - **BLE Scan Active = off** → the scan stopped by itself. Firmware bug.
   - **Scan Active = on, Adverts Seen climbing, Scale Last Seen growing** → the scan works but the scale isn't advertising.
   - **Scan Active = on, Adverts Seen flat for 15+ min** → the scan is running but receiving nothing (radio starvation).

NimBLE filters duplicates within a scan session, so **BLE Adverts Seen** only
counts new devices and climbs slowly. What matters is whether it moves at
all over 10–15 minutes; phones rotate their addresses, so it normally does.

## Installing

1. **Back up the exact firmware that's running now (recommended).** Connect
   to the Home Assistant Samba share and look under
   `config/esphome/.esphome/build/timemore-dot-display/` for
   `firmware.ota.bin`. It's in `.pioenvs/timemore-dot-display/` on older
   ESPHome builds, or `build/` on newer ones. Copy it somewhere safe. Check
   its date is **22 Sep 2026, ~16:23**. If it's newer, it isn't the deployed
   build, so don't rely on it. Do this **before** installing the diagnostics
   build, which overwrites it.
2. **Save a copy of your current `timemore-dot-display.yaml`** from the
   ESPHome add-on. This is your revert file.
3. Replace it with `timemore-dot-display.yaml` from this branch (your
   `secrets.yaml` is unchanged), then **Install**.

## Reverting

Pick one:

- **Same source, rebuilt:** put back the YAML you saved in step 2 and
  Install. It builds from `main`, which is the deployed source. To pin it
  permanently even if `main` changes later, edit that YAML:
  `@main` → `@deployed-2026-09-22` and `ref: main` → `ref: deployed-2026-09-22`.
  Your add-on is now ESPHome 2026.11.1 rather than 2026.9.0, so this is the
  same source built with a newer ESPHome, not a byte-identical binary.
- **Byte-identical:** flash the binary you saved in step 1 over Wi-Fi from a
  computer with ESPHome installed. First enter your OTA password
  (`ota_password` in `secrets.yaml`) without echoing it:

  ```bash
  read -rs ESPHOME_OTA_PASSWORD && export ESPHOME_OTA_PASSWORD
  ```

  Then upload:

  ```bash
  esphome upload --file firmware.ota.bin --device 192.168.2.200
  ```

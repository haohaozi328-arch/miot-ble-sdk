# miot-ble-sdk

[![CI](https://github.com/haohaozi328-arch/miot-ble-sdk/actions/workflows/ci.yml/badge.svg)](https://github.com/haohaozi328-arch/miot-ble-sdk/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/tag/haohaozi328-arch/miot-ble-sdk?label=release)](https://github.com/haohaozi328-arch/miot-ble-sdk/releases)
[![Devices](https://img.shields.io/badge/verified%20devices-44-blue)](#verified-device-matrix-44-devices)
[![Standard](https://img.shields.io/badge/C-11-informational)](#)
[![License](https://img.shields.io/badge/license-Non--Commercial-orange)](#license--disclaimer)

[中文](README.md) | English

> **Zero App hooks / Xposed / Magisk / LSPatch required.**
> Whether a device is accepted depends solely on device-side protocol compliance with the **official stock Mi Home (Mijia) App**.
>
> **Daikin Air Sensor / Thermo 3 Pro / Shuse Flashing Guide**: [docs/daikin-mibeacon-limits.md](docs/daikin-mibeacon-limits.md) · Bridge Example [`examples/daikin_bry_bridge`](examples/daikin_bry_bridge/main.c)
> - **3 Pro (`0x9AB9`, [`t3pro_adv`](esp32/t3pro_adv))**: 4 slots (Temp/Humidity/CO₂/Battery, `0x5C01/0x5C02/0x601D/0x100A`), no PM2.5/HCHO/TVOC;
> - **Shuse (`0x6651`, [`airm_adv`](esp32/airm_adv))**: 6 slots (Temp/Humidity/AQI/CO₂/HCHO/TVOC), maps PM2.5 → AQI, covers `BRY88AA151K / AB151K` flashing limits & 6 community implementations.

Pure C11 **MIoT BLE Spec v2 & MiBeacon v5** device-side SDK — **44 real-device verified profiles, 45/45 capture replay CI matrix, and vendor private GATT/Spec extensions map**, working directly with the stock Mi Home App.

![43 Real-Device Verified Matrix](docs/social-preview.png)

Core value: **every wire format is verified against stock Android Mi Home App parsing (`com.miot.spec` `ud5`/`gyb`/`kt4`) and over-the-air captures**, including undocumented framing details that determine whether the App accepts or silently drops a packet (see [docs/protocol.md](docs/protocol.md) §4.2).

```
┌──────────────────────────────────────────────────────────┐
│  Your Device Logic (Scale / Thermo / Light / Sensor...)  │
├──────────────────────────────────────────────────────────┤
│  miot_profiles  44 verified device profiles (table below)│
│  miot_beacon    MiBeacon v5 encrypted advertisements     │
├──────────────────────────────────────────────────────────┤
│  miot_device    Session + dispatch + props + reporting   │
│  ├─ miot_spec   Spec v2 plaintext codec (host-testable)  │
│  ├─ miot_props  Table-driven property get/set engine     │
│  ├─ miot_ag2    ag2 reliable transport (18B / 512B)      │
│  └─ miot_crypto Crypto abstraction (RC4/HKDF/ECDH/CCM)   │
├──────────────────────────────────────────────────────────┤
│  miot_auth      Standard Auth (REGISTER + LOGIN)         │
├──────────────────────────────────────────────────────────┤
│  miot_port      HAL callbacks (notify / time / RNG / log)│
├──────────────────────────────────────────────────────────┤
│  Platform: ESP32-C3 + NimBLE / Zephyr / Linux BlueZ / ...│
└──────────────────────────────────────────────────────────┘
```

## Three Channel Types & Downlink Options

| Channel | Connection | Bind & Data Path |
|---|---|---|
| **Spec GATT** | Persistent | Standard Auth (`ECDH P-256 REGISTER` + `HKDF LOGIN`) → `ag2` + `k61` encrypted `miot-spec` over `0x001A/0x001B` |
| **MiBeacon Adv** | Bind-only | MiBeacon v5 AES-CCM encrypted advertisements → Mijia BLE Gateway decrypts and uploads to cloud |
| **Event** | Bind-only | Button click/double/hold events sent via encrypted MiBeacon frames |

> **Need cloud downlink / XiaoAi voice control?** All 3 BLE GATT/Adv paths above are uplink/local-only.
> - **IR Downlink** ([`esp32/ir_bus`](esp32/ir_bus)): Use a XiaoAi speaker to send IR commands to ESP32.
> - **Official Mesh Module + MCU Bridge** ([`esp32/mcu_uart`](esp32/mcu_uart)): Pair an official salvaged Mesh module (which holds factory private keys for `pkg4`) with your MCU over UART.
> - **Pure Software BLE Mesh / WiFi**: Blocked by factory-provisioned per-device private keys (`pkg4` signing) / cloud `miio` device tokens (see [docs/mesh-ref/provisioning/](docs/mesh-ref/provisioning/)).

## Five Essential Pitfalls

1. **Always derive a unique MAC**: Flashing the raw chip MAC triggers Mi Home deduplication (device becomes invisible after re-adding).
2. **Never copy object IDs blindly across models**: Modern specs use `eid = 0x4000 | (siid << 10) | (piid - 1000)`. Wrong IDs bind fine but get silently dropped by the gateway.
3. **Payload data type matters more than object ID**: Sending battery as `95%` when the spec expects an enum `0/1` causes silent gateway drops (`null` in cloud).
4. **One object per MiBeacon frame**: Packing multiple objects past 26B fails (`rc=-2`); multi-slot devices must rotate one object per frame.
5. **NimBLE host stack & Android GATT cache**: Complex spec devices (`scale_adv`, `cup_adv`, `occ_pop2_adv`) need `HOST_TASK_STACK_SIZE=8192`; toggle phone Bluetooth after reflashing `nightl2_adv` to avoid `status 133`.

## Verified Device Matrix (44 Devices)

All 44 devices have been tested end-to-end against the stock Android Mi Home App (scan → bind → data exchange).

- ✅ Verified working　⚠️ Usable with known issues　❌ Not yet working (kept for protocol research)
- Clean stock App compatibility matrix → [docs/clean-app-matrix.md](docs/clean-app-matrix.md)
- Per-device test checklist → [docs/testing.md](docs/testing.md)
- Vendor private extensions map → [docs/vendor-private-extensions.md](docs/vendor-private-extensions.md)

| # | Device | Model / Spec | PID | Channel | Status | Project |
|---|--------|--------------|-----|---------|--------|---------|
| 1 | Mi Body Composition Scale S400 | `MJTZC01YM` / `yunmai.scales.ms103` | `0x30D9` | spec | ✅ Live UI + body report + cloud history | [`scale_adv`](esp32/scale_adv) · [`scale_s400`](examples/scale_s400) |
| 2 | Mi Temperature & Humidity Monitor 2 | `LYWSD03MMC` / `cgllc-cgdk3` | `0x055B` | spec + adv | ✅ Live UI readings | [`thermo_gatt`](esp32/thermo_gatt) · [`thermometer`](examples/thermometer) |
| 3 | Mi Motion-Activated Night Light 2 | `MUE4094RT` | `0x03DD` | Legacy bind + NUS | ✅ Bind + UI + brightness/delay/scene + BOOT trigger | [`nightl2_adv`](esp32/nightl2_adv) · [`night_light`](examples/night_light) |
| 4 | Mi Smart Mosquito Repellent | `WX08ZM` | `0x040A` | `0xA2` bind + Adv / `0001` login | ⚠️ `0xA2` bind + gateway cloud upload (76%/65%) verified; phone BLE `0001` login & `001B` `ag2` ready, switch frame pending real-device capture | [`wx08zm_gatt`](esp32/wx08zm_gatt) · [`repeller`](examples/repeller) |
| 5 | Mi Wireless Switch (Dual) | `XMWXKG01YL` / `yeelink.remote.contrl` | `0x1949` | event | ✅ Bind + click/double-click to cloud | [`btn2_adv`](esp32/btn2_adv) · [`button_event`](examples/button_event) |
| 6 | Xiaomi Wireless Switch (Single) | `XMWXKG01CM` | `0x2387` | event | ✅ Click/double/hold automation (`0x4E0C..0E`) | [`btn1_adv`](esp32/btn1_adv) · [`button`](examples/button) |
| 7 | V5 8-Key Wireless Switch | `giot.remote.v58kwm` | `0x3F3A` | event | ✅ Click/double/hold to cloud | [`v5kwm_adv`](esp32/v5kwm_adv) |
| 8 | Mi Formaldehyde Detector | `JQJCY01YM` | `0x02DF` | adv | ✅ Bind + persistent readings | [`hcho_adv`](esp32/hcho_adv) · [`sensor_hcho`](examples/sensor_hcho) |
| 9 | Mi Door & Window Sensor 2 | `MCCGQ02HL` | `0x098B` | adv | ✅ Open/close events to cloud | [`door_adv`](esp32/door_adv) · [`sensor_door`](examples/sensor_door) |
| 10 | Xiaomi Door & Window Sensor 3 | `xiaomi.magnet.03` | `0x8C05` | adv | ✅ Open/close + enum battery (`0x480C`) | [`door3_adv`](esp32/door3_adv) |
| 11 | Mi Motion Sensor 2 | `RTCGQ02LM` | `0x0A8D` | adv | ✅ Motion + lux to cloud | [`motion_adv`](esp32/motion_adv) · [`sensor_motion`](examples/sensor_motion) |
| 12 | Xiaomi Motion Sensor 2S | `XMPIRO25XS` / `xiaomi.motion.pir1` | `0x3531` | adv + confirm | ✅ Motion + lux (`solicited` pairing) | [`pir2s_adv`](esp32/pir2s_adv) |
| 13 | Xiaomi Occupancy Sensor | `XMOSB01XS` / `xiaomi.sensor_occupy.03` | `0x4683` | adv | ✅ Presence + lux to cloud | [`occ_adv`](esp32/occ_adv) |
| 14 | Mi Flood Detector | `SJWS01LM` | `0x0863` | adv | ✅ Leak events to cloud | [`leak_adv`](esp32/leak_adv) · [`sensor_leak`](examples/sensor_leak) |
| 15 | Xiaomi Temp & Humidity Monitor 3 Mini | `MJWSD06MMC` | `0x55B5` | adv | ✅ Temp/humidity/battery rotation | [`thermo_t3m`](examples/thermo_t3m) · `multi_dev` |
| 16 | Xiaomi Temp & Humidity Monitor 3 Pro | `MJWSD07MMC` | `0x9AB9` | adv (button wake) | ✅ Temp/humidity/CO₂ + XiaoAi query (4-slot limit: [Daikin/3 Pro guide](docs/daikin-mibeacon-limits.md)) | [`t3pro_adv`](esp32/t3pro_adv) · [`daikin_bry_bridge`](examples/daikin_bry_bridge/main.c) |
| 17 | Gas Sensor GA500 | `mirsz.sensor_gas.ga500` | `0x392D` | adv | ✅ Concentration + alarm automation | [`gas_adv`](esp32/gas_adv) |
| 18 | Smoke Sensor S500 | `mirsz.sensor_smoke.s500` | `0x392E` | adv | ✅ Fire alarm to cloud | [`smoke_adv`](esp32/smoke_adv) |
| 19 | Smart Pet Waterer | `xiaomi.pet_waterer.002` | `0x399A` | adv | ✅ Water/filter/battery rotation | [`petwater_adv`](esp32/petwater_adv) |
| 20 | Mi Night Light 2 (BLE) | `yeelink.light.nl1` | `0x07F6` | adv | ✅ Idle duration bidirectional | [`nl1_adv`](esp32/nl1_adv) |
| 21 | Linptech Pressure Sensor | `linp.senpres.ps1bb` | `0x3F4C` | adv | ✅ Presence + battery | [`senpres_adv`](esp32/senpres_adv) |
| 22 | HHCC Plant Monitor | `hhcc.plantmonitor.v1` | `0x0098` | adv | ✅ Moisture/EC/lux/temp 4-slot | [`plant_adv`](esp32/plant_adv) |
| 23 | Shuse Air Monitor (BLE) | `shuse.airm.ss006` | `0x6651` | adv | ✅ 6 environmental metrics to cloud (6-slot flashing guide: [Daikin/Shuse doc](docs/daikin-mibeacon-limits.md)) | [`airm_adv`](esp32/airm_adv) |
| 24 | Xiaomi Smoke Guard 2 | `xiaomi.sensor_smoke.yg2` | `0x7ABA` | adv | ✅ Status enum + battery | [`smoke2_adv`](esp32/smoke2_adv) |
| 25 | Xiaomi Flood Guard 2 | `xiaomi.flood.oh83w` | `0x6375` | adv | ✅ Flood/rain/battery (`0x4806/487B/4C03`) | [`flood2_adv`](esp32/flood2_adv) |
| 26 | Sharge 100W Mini Plug (BLE) | `sharge.plug.sj01` | `0x1E1C` | spec | ✅ Switch set → pushback loop | [`outlet_adv`](esp32/outlet_adv) |
| 27 | Mi Sonic Electric Toothbrush T501 | `soocare.toothbrush.1501` | `0x1FF3` | adv | ✅ Battery/charging/brush head | [`toothbrush_adv`](esp32/toothbrush_adv) |
| 28 | Xiaomi Oscillation Toothbrush Pro | `xiaomi.toothbrush.24p` | `0x6800` | adv | ✅ Battery/charging/brush head | [`brushpro_adv`](esp32/brushpro_adv) |
| 29 | Xiaomi Car Magnetic Fill Light | `careco.nlight.o654` | `0x6266` | spec | ✅ Power/brightness/CCT/mode/time sync | [`carlight_adv`](esp32/carlight_adv) |
| 30 | PTX Wireless Switch (BLE) | `090615.remote.btsw1` | `0x38BB` | adv | ✅ Click/double/hold/low-batt events | [`ptxsw1_adv`](esp32/ptxsw1_adv) |
| 31 | Mi Thermostatic Kettle Pro | `yunmi.kettle.v13` | `0x1809` | spec | ✅ 17 props + mode/duration/temp loop | [`kettle_adv`](esp32/kettle_adv) |
| 32 | Xiaomi Smart Car Diffuser | `xiaomi.diffuser.xwczxf` | `0x39E6` | spec | ✅ 11 props + level/scent RW | [`diffuser_adv`](esp32/diffuser_adv) |
| 33 | Xiaomi Magnetic Phone Cooler | `xiaomi.cooler.r02p` | `0x52AA` | spec | ✅ 14 props + mode/temp/RGB | [`cooler_adv`](esp32/cooler_adv) |
| 34 | Xiaomi Wireless Label Printer | `xiaomi.printer.label` | `0x34FE` | spec + `001F/0020` | ✅ Spec + `001F/0020` A3/AES-CBC/CRC32 print channel | [`printer_label_adv`](esp32/printer_label_adv) |
| 35 | Linptech Occupancy Sensor ES3 (Batt) | `linp.sensor_occupy.es2` | `0x50FB` | adv | ✅ Presence + lux + duration | [`occ_es3_adv`](esp32/occ_es3_adv) |
| 36 | Linptech Temp & Humidity KS2 | `KS2BB` / `linp.sensor_ht.ks2bb` | `0x520B` | adv | ✅ Temp/humidity/batt + button `0x560C..0E` | [`ks2_adv`](esp32/ks2_adv) |
| 37 | Miaomiaoce CO₂ Monitor | `MHO-H413` / `miaomiaoce.airm.co2` | `0x6BDF` | adv + `ebe0ccb0` | ✅ MiBeacon + `ebe0ccb0` live GATT | [`miao_co2_adv`](esp32/miao_co2_adv) |
| 38 | BWLife Smart Insulated Cup | `bwlife.cup.01` | `0x4024` | spec | ✅ Temp/batt/time/reminders/music | [`cup_adv`](esp32/cup_adv) |
| 39 | Letianpai Presence Sensor POP2 | `rhj.sensor_occupy.l730d` | `0x5BBA` | spec + adv | ✅ Presence + lux + settings + find | [`occ_pop2_adv`](esp32/occ_pop2_adv) |
| 40 | Muxnw Heated Coaster M76 | `muxnw.airrtc.m76` | `0x5A60` | spec | ✅ Power/mode(1~5)/timer(0~16H) | [`thermo_m76_adv`](esp32/thermo_m76_adv) |
| 41 | HHGPK Smart Humidifier H10P | `zh001.humidifier.h10p` | `0x805F` | spec | ✅ Mode/humidity/RGB/timer(0~720m) | [`humid_h10p_adv`](esp32/humid_h10p_adv) |
| 42 | YBB Neck Massager v2 | `ybb.magic_touch.jz` | `0x3AC1` | spec + adv | ✅ Power/mode/heat/timer/level (`ybb-spec` `siid 4`) | [`massager_ybb_adv`](esp32/massager_ybb_adv) |
| 43 | Smooky Smart Jump Rope | `smooky.jmprope.ts43` | `0x3351` | spec + adv | ✅ Count/time/status/batt/mode/speed | [`jmprope_ts43_adv`](esp32/jmprope_ts43_adv) |
| 44 | Linptech Door & Window Sensor | `linp.magnet.m1` | `0x1889` | adv + event | ✅ Status (`0x4804`: 1=Open/2=Closed) + history events (`0x4A12`/`0x4A13`) + batt (`0x4C03`) | [`magnet_linp_adv`](esp32/magnet_linp_adv) |

### 45+ Other Devices: DIY Exploration with Docs & AI

The table above covers 44 verified reference devices; **additional models are left for self-exploration**—hand your target's **Model / PID / `miot-spec` / `btsnoop` capture** to an AI agent following [docs/new-device-agent-guide.md](docs/new-device-agent-guide.md) and [docs/vendor-private-extensions.md](docs/vendor-private-extensions.md).

**Capability Boundaries (what works vs. what does not):**
- ✅ **Supported**: Standard **MiBeacon v5 Adv/Event** devices (gateway cloud upload + automations) and **BLE GATT Spec v2** devices (direct phone BLE control, including Tier 1–3 vendor extensions once captured).
- ❌ **Out of Scope (Hard Limits)**:
  1. **Pure Software BLE Mesh / Wi-Fi**: Blocked by factory-provisioned per-device private keys (`pkg4` signing) and cloud `miio` tokens. Use a salvaged official Mesh module over UART ([`esp32/mcu_uart`](esp32/mcu_uart)) or IR ([`esp32/ir_bus`](esp32/ir_bus)) if you need cloud downlink / XiaoAi voice control.
  2. **Xiaomi Wearables (Bands / Watches / MiWear stack)**: Uses a separate proprietary stack, not MIoT BLE Spec.
  3. **Undocumented Encrypted Private Channels**: Devices that bypass `miot-spec` with custom encrypted GATT/SPP cannot be built from Spec JSON alone and require real-device `btsnoop` captures.
  4. **No Remote Cloud Downlink**: Direct BLE GATT devices only respond while the phone is within BLE range.

## Quick Start

### Host Build, Unit Tests & 45-Device Replay Matrix (No Hardware Needed)

```bash
cmake -B build && cmake --build build
ctest --test-dir build -R "^(psk|adv_probe|spec_set|replay)$" --no-tests=error --output-on-failure
python tools/replay_matrix.py --strict   # 45-device regression fixtures (test/fixtures/)
./build/example-thermometer              # prints a properties_changed frame
```

- [`test/fixtures/`](test/fixtures/): 41 hand-crafted `.cap` regression fixtures (verifies codec & protocol stability).
- [`test/captures/`](test/captures/): Reserved for real `btsnoop` / `.pcap` captures (`python tools/replay_matrix.py --pcap <file>`).

### Flash to ESP32-C3

```bash
cd esp32/thermo_gatt   # or any device folder in the table above
idf.py set-target esp32c3
idf.py build
idf.py -p COM5 erase-flash flash monitor
```

## Documentation

- [AGENTS.md](AGENTS.md) / [QUICKSTART.md](QUICKSTART.md) — AI / human quickstart guides
- [docs/new-device-agent-guide.md](docs/new-device-agent-guide.md) — **New-Device AI Agent Playbook** (copy-paste prompts + pipeline to add a new device)
- [docs/protocol.md](docs/protocol.md) — Auth flow, `ag2` framing, Spec v2 codec, S400 data plane
- [docs/vendor-private-extensions.md](docs/vendor-private-extensions.md) — **4-tier map of vendor private GATT / `siid` / SPP extensions**
- [docs/troubleshooting.md](docs/troubleshooting.md) — Decision tree (104 / scan / connect / no-data)
- [docs/clean-app-matrix.md](docs/clean-app-matrix.md) — Stock App compatibility matrix
- [docs/psk-auth.md](docs/psk-auth.md) — Legacy PSK auth notes
- [docs/testing.md](docs/testing.md) — Per-device verification checklist
- [docs/mesh-ref/](docs/mesh-ref/) — BLE Mesh reference & provisioning key findings

## License & Disclaimer

> ⚠️ **For educational and research purposes only. Commercial use is strictly prohibited.** (See [LICENSE](LICENSE).)
> Protocol formats are derived from independent interoperability research on BLE communications; **not affiliated with, authorized, or endorsed by Xiaomi**. `MIoT` / `Mijia` / `米家` are trademarks of their respective owners.
> Please read [NOTICE.md](NOTICE.md) before use.

Non-commercial license — see [LICENSE](LICENSE).

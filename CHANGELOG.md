# Changelog

All notable changes to this project will be documented in this file.

## [1.1.0] - 2026-12-10

### Added
- **#42 YBB Neck Massager v2 (`ybb.magic_touch.jz`, `0x3AC1`)** in [`esp32/massager_ybb_adv`](esp32/massager_ybb_adv) — first `massager` (`0000A083`) category profile, verified on stock Mi Home App (`4.1`–`4.6` under `ybb-spec`).
- **#43 Smooky Smart Jump Rope (`smooky.jmprope.ts43`, `0x3351`)** in [`esp32/jmprope_ts43_adv`](esp32/jmprope_ts43_adv) — first `jump-rope` (`0000A0B6`) category profile, verified on stock Mi Home App (`siid 2/3/4/5` with 250ms dual-batch reporting).
- Updated regression replay matrix (`43/43 PASS`) and [`docs/social-preview.png`](docs/social-preview.png) to 43 verified devices.

## [1.0.0] - 2026-12-10

### Added
- **41 Real-Device Verified Profiles** across Spec GATT, MiBeacon v5 Broadcast/Event, and Vendor Private Extensions (`esp32/*_adv`, `esp32/*_gatt`, `examples/*`).
- **Vendor Private Extensions Map**: [`docs/vendor-private-extensions.md`](docs/vendor-private-extensions.md) documenting the 4-tier taxonomy (high-`siid` `k61`, `0xFE95` extra characteristics `001F/0020`, standalone 128-bit GATT services `ebe0ccb0`/NUS, and out-of-band BR/EDR SPP `00001101`), including H5 session protection analysis.
- **41-Device Replay Matrix & CI**:
  - C11 host replay harness [`test/host_replay.c`](test/host_replay.c) with built-in RFC 3610 AES-128-CCM.
  - 41 per-device regression fixtures in [`test/fixtures/`](test/fixtures/) and real-capture directory [`test/captures/`](test/captures/).
  - [`tools/replay_matrix.py`](tools/replay_matrix.py) supporting both `.cap` fixtures and raw `btsnoop`/`.pcap` parsing.
  - GitHub Actions workflow [`.github/workflows/ci.yml`](.github/workflows/ci.yml).
- **Documentation**: [`README_EN.md`](README_EN.md), [`docs/daikin-mibeacon-limits.md`](docs/daikin-mibeacon-limits.md), and 41-device social preview [`docs/social-preview.png`](docs/social-preview.png).

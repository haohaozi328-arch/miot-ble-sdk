# Security Policy

## Scope

`miot-ble-sdk` is an educational and interoperability research project documenting MIoT BLE Spec v2, MiBeacon v5, and device-side GATT/advertising behavior.

- This repository does **not** ship Xiaomi proprietary firmware, private keys, or App-side hook modules.
- Any protocol keys documented in `docs/` (such as hardcoded symmetric keys observed in public client plugins) are recorded strictly for interoperability analysis and security boundary documentation (e.g., H5 session protection notes in `docs/vendor-private-extensions.md`).

## Reporting an Issue

If you discover a memory-safety bug in the C11 SDK (`src/`), a parsing out-of-bounds issue, or an unintended secret/credential committed to the repository:

1. Please open a private security advisory on GitHub (or contact the repository maintainer directly before public disclosure if it involves sensitive credentials).
2. Include reproduction steps, affected commit/tag, and minimal test input.

# Contributing to miot-ble-sdk

Thank you for helping improve `miot-ble-sdk`!

## Ground Rules

1. **Zero App Hooks**: Do not submit Xposed/Magisk/LSPatch modules or anything that modifies the stock Mi Home App.
2. **Non-Commercial Scope**: Contributions must respect [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).
3. **Verifiable Evidence**: Distinguish clearly between:
   - **Regression fixtures** (`test/fixtures/*.cap`): verifies SDK encoding/decoding stability.
   - **Real captures** (`test/captures/*.pcap` / `btsnoop_hci.log`): proves wire-level match against real devices.

## Adding or Updating a Device Profile

1. Add or update the profile in `src/miot_profiles.c` and/or `esp32/<device>_adv/`.
2. Add a corresponding regression fixture in `test/fixtures/<NN>_<slug>.cap`.
3. Run the host test suite and 41-device replay matrix before opening a PR:

```bash
cmake -B build && cmake --build build
ctest --test-dir build -R "^(psk|adv_probe|spec_set|replay)$" --no-tests=error --output-on-failure
python3 tools/replay_matrix.py --strict
```

4. If modifying ESP32 firmware targets, run `./tools/build_all.sh` where ESP-IDF is available.
5. For real-device field test reports, please use the issue templates in `.github/ISSUE_TEMPLATE/`.

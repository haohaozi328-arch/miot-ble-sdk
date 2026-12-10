# #43 Smooky 智能跳绳（`smooky.jmprope.ts43` / `0x3351`）

> 品类：**智能跳绳（`jump-rope`, `0000A0B6`）** — `miot-ble-sdk` 首个 `jump-rope` 品类示例。

## 设备信息

| 项目 | 值 |
| :--- | :--- |
| Model | `smooky.jmprope.ts43` |
| PID (`pdId`) | `0x3351` (`13137`) |
| 协议 | 纯蓝牙 BLE（标准 Spec `siid 2/3` + Tier 1 私有 Spec `siid 4/5` + MiBeacon v5） |
| 派生 MAC 后两字节 | `0xEB:0x01` |
| NVS 命名空间 | `jmpropets43` |
| Spec 快照 | [`docs/spec-snapshots/_spec_smooky-ts43.json`](../../docs/spec-snapshots/_spec_smooky-ts43.json) |

## 编译与烧录

```bash
cd esp32/jmprope_ts43_adv
idf.py set-target esp32c3
idf.py build
idf.py -p COM8 erase-flash flash monitor
```

## 串口与按键模拟

- 短按 `BOOT` 键：切换运动状态（`Idle <-> Working Start`）并模拟跳绳 `+25` 次、`+15s`
- `jump N`：设置跳绳次数（同步更新连续跳绳）
- `status 0..4` / `mode 1..3` / `speed N` / `bat 0..100` / `info` / `factory`

# #42 YBB 颈椎按摩仪 v2（`ybb.magic_touch.jz` / `0x3AC1`）

> 品类：**按摩仪（`massager`, `0000A083`）** — `miot-ble-sdk` 首个 `massager` 品类示例。

## 设备信息

| 项目 | 值 |
| :--- | :--- |
| Model | `ybb.magic_touch.jz` |
| PID (`pdId`) | `0x3AC1` (`15041`) |
| 协议 | 纯蓝牙 BLE（Tier 1 私有 Spec `siid 4` + MiBeacon v5） |
| 派生 MAC 后两字节 | `0xEA:0x01` |
| NVS 命名空间 | `massagerybb` |
| Spec 快照 | [`docs/spec-snapshots/_spec_ybb-jz.json`](../../docs/spec-snapshots/_spec_ybb-jz.json) |

## 属性映射（`siid 4: urn:ybb-spec:service:massage`）

| `siid.piid` | 名称 | 类型 | 范围 / 枚举 |
| :--- | :--- | :--- | :--- |
| `4.1` | `on` | `bool` | `0 / 1` |
| `4.2` | `mode` | `uint8` | `0=ZiDong, 1=GuaSha, 2=AnMo, 3=QiaoDa, 4=ZhengJiu` |
| `4.4` | `heat` | `bool` | `0 / 1` |
| `4.5` | `massage-time` | `uint8` | `1..30` 分钟 |
| `4.6` | `level` | `uint8` | `0..15` 档 |

## 编译与烧录

```bash
cd esp32/massager_ybb_adv
idf.py set-target esp32c3
idf.py build
idf.py -p COM8 erase-flash flash monitor
```

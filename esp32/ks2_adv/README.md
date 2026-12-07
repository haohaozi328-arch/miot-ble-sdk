# ks2_adv — 领普温湿度计 KS2（`linp.sensor_ht.ks2bb` / PID `0x520B`）

- **型号**：`linp.sensor_ht.ks2bb`（`KS2BB`，pdid `21003` / `0x520B`）
- **URN**：`urn:miot-spec-v2:device:temperature-humidity-sensor:0000A00A:linp-ks2bb:1`
- **默认 MAC**：`10:00:3B:CE:77:02`（base `0x77:0x01`），NVS 命名空间 `ks2bb`

## 对象号与 Spec 映射

| 功能 | MIoT Spec | MiBeacon 对象号 | 格式 |
|---|---|---|---|
| 温度 | `2.p.1001` | `0x4801` | `float32` (℃) |
| 湿度 | `2.p.1002` | `0x4802` | `uint8` (%) |
| 电量 | `4.p.1003` | `0x5003`（可用 `objbatt` 切换 `0x100A`） | `uint8` (0~100%) |
| 单击 | `5.e.1012` | `0x560C` | 事件帧 |
| 双击 | `5.e.1013` | `0x560D` | 事件帧 |
| 长按 | `5.e.1014` | `0x560E` | 事件帧 |

## 串口命令与按键

- `temp <float>` / `hum <0..100>` / `batt <0..100>`：修改数值、存入 NVS 并立即广播 + GATT 推送
- `click` / `double` / `hold`（或物理 BOOT 键短按 / 双击 / 长按 ≥1s）：触发按键事件快广播
- `objbatt <hex>`：运行时切换电量对象号（默认 `0x5003`）
- `info`：打印当前状态与对象号
- `factory`（或长按 BOOT ≥5s）：擦除 NVS 并重启

# 大金 BRY88AA151K / AB151K → 米家桥接：槽位与上云限制说明

> 目标：收编大金空气传感器（`BRY88AA151K`、`BRY88AB151K`，内置 ESP32 + CM1106 CO₂ + HDC1080 温湿度 + PM2.5）刷机接入米家时的重复踩坑，明确**官方档案槽位上限、31B 广播分帧、网关上云规则与控制边界**。
> 配套示例见 [`examples/daikin_bry_bridge/main.c`](../examples/daikin_bry_bridge/main.c)。

---

## 1. 为什么常用「温湿度计 3 Pro（`0x9AB9`）」做桥接档案？

通过模拟已入库且支持蓝牙网关转发的 MiBeacon v5 设备，可以**免写米家插件、免刷网关**直接把大金面板/新风的传感器数据送进米家 App、小爱语音查询和米家自动化。

但不同米家官方档案在**网关本地产品表**里写死了允许解析的对象 ID（槽位），**多发或错发都会被网关静默丢弃**。

---

## 2. 槽位上限对照（踩坑核心：3 Pro 只有 4 个槽位）

| 米家模拟档案 | PID | 槽位数 | 允许的对象 ID 与类型 | 大金可映射字段 | 缺失 / 不支持字段 |
|---|---|---|---|---|---|
| **温湿度计 3 Pro**<br>`MJWSD07MMC` | `0x9AB9` | **4 槽位** | `0x5C01` 温度 (f32 ℃)<br>`0x5C02` 湿度 (u8 %)<br>`0x601D` CO₂ (u16 ppm)<br>`0x100A` 电量 (u8 %) | 室内温度、湿度、CO₂、虚拟电量(100) | **无 PM2.5 / HCHO / TVOC / 空调开关 / 模式 / 设定温度** |
| **树色空气检测仪**<br>`shuse.airm.ss006` | `0x6651` | **6 槽位** | 温/湿/AQI/CO₂/HCHO/TVOC | 室内温度、湿度、CO₂、甲醛/TVOC | HCHO·TVOC 官方 range `[0, 2]`；无空调控制 |
| **秒秒测 CO₂ 检测仪**<br>`miaomiaoce.airm.co2` | `0x6BDF` | **4 槽位** | CO₂(`0x4C1D`) / 温(`0x4C01`) / 湿(`0x4C08`) / 电量(`0x5003`) | 室内温度、湿度、CO₂ | 同样无 PM2.5 与空调控制；且需私有 GATT 消除主页"未连接" |

> **关键结论**：选用 **3 Pro（`0x9AB9`）** 时，务必使用 `0x5C01 / 0x5C02 / 0x601D / 0x100A`，不要沿用 3 mini 的 `0x4C01 / 0x4C02`（页面恒 `--`），也不要强行塞入 PM2.5 或空调属性。

---

## 3. 广播帧长与分帧轮播限制

- 传统 BLE 广播包上限 **31 字节**；
- MiBeacon v5 加密帧固定开销（`FC 2B + PID 2B + cnt 1B + MAC 6B + counter_ext 3B + MIC 4B` + AD/UUID 头）后，单帧仅剩约 **11 字节**对象载荷；
- 3 Pro 的 4 个对象编码后分别为 `7B(温度) + 4B(湿度) + 5B(CO₂) + 4B(电量) = 20B`，**单帧装不下**，必须拆成多帧轮播：
  - 帧 0：`0x5C01`（温度）+ `0x5C02`（湿度）
  - 帧 1：`0x601D`（CO₂）
  - 帧 2：`0x100A`（电量，常电桥接固定 `100`）
- 轮播间隔建议 `1500ms`（一轮 3 帧约 `4.5s`），网关侧即可稳定收齐。

---

## 4. 网关上云与重启防丢帧规则

1. **`fcnt` 必须单调递增（防重启丢帧）**
   - 蓝牙网关按 32 位 `frame_cnt` 判重；如果 ESP32 断电重启后 `fcnt` 从 `1` 重新开始，网关会认为旧帧重放而**整包丢弃**。
   - 解法：NVS 持久化 `fcnt`，每次上电启动主动跳加 `FCNT_BOOT_JUMP = 20000`（参考 [`esp32/t3pro_adv`](../esp32/t3pro_adv)）。
2. **数值不变不上云**
   - 蓝牙网关对连续相同的属性值只上报一次；历史曲线需要多个不同数据点才会开始绘制。真实大金传感器读数自然波动即可满足；若静态测试可加最小扰动。
3. **无下行控制通道（重要边界）**
   - MiBeacon 广播模型是**纯上行**：可以在米家 App 看数值、问小爱同学“客厅温度/CO₂”、做“如果 CO₂ > 1000 …”自动化触发源；
   - **不能通过 3 Pro 档案反控大金空调开关/模式/温度**。若需要双向控制或拓展更多属性，请改走 GATT 直连或参考下方多槽位方案。

---

## 5. 社区相关项目链接（6 套典型实现）

以下为 GitHub 上针对大金 `BRY88AA151K` / `BRY88AB151K` 的代表性开源项目（覆盖 MiBeacon 接入米家与 ESPHome/BLE 改机）：

| 项目 | 路线 | 说明 |
|---|---|---|
| [`louliangsheng/daikin-air-sensor`](https://github.com/louliangsheng/daikin-air-sensor) | ESPHome + 米家 (`miot-t3pro`) | BRY88AA151K/AB151K ESPHome 固件，含伪装米家温湿度计 3 Pro 直连米家方案 |
| [`Van64-A/airm_daikin_ss006`](https://github.com/Van64-A/airm_daikin_ss006) | MiBeacon v5 (`0x6651`) | 移植为树色空气检测仪 SS006（6 槽位），走 MiBeacon v5 加密广播接入米家蓝牙网关 |
| [`loke-duan/daikin-air-sensor`](https://github.com/loke-duan/daikin-air-sensor) | ESPHome | 面向 Daikin G1/G2（BRY88AA151K/AB151K）空气传感器的 ESPHome 固件 |
| [`LarryWu233/daikin-air-sensor`](https://github.com/LarryWu233/daikin-air-sensor) | ESPHome | 基于 louliangsheng 二次开发，适配 CM1106 固件版本差异 |
| [`kugooer/daikin-bry88ab151k-esphome`](https://github.com/kugooer/daikin-bry88ab151k-esphome) | ESPHome | 含 ZE08C 甲醛驱动、协议分析与编译环境实录 |
| [`lipeiyu923-max/daikin-air-sensor-ble`](https://github.com/lipeiyu923-max/daikin-air-sensor-ble) | 原生 BLE | 自研 ESP32 BLE 固件 + macOS 菜单栏 App，含无线 OTA 与完整 BLE 协议文档 |

---

## 6. 树色路线（`0x6651`，6 槽位）：什么时候该从 3 Pro 换过来

3 Pro 只有 4 个槽位，PM2.5 / TVOC / 甲醛 一律上不了云。如果大金板子上的传感器比 4 个多，换树色档案是唯一不写插件、不刷网关的解法。

**档案**：`urn:miot-spec-v2:device:air-monitor:0000A008:shuse-ss006:1`（`shuse.airm.ss006`），PID **`0x6651`**，扫描名「树色空气检测仪（BLE）」，spec `status=released`。

### 6.1 六个槽位（已核对官方 spec）

| 属性 | `siid.piid` | 广播 `eid` | 格式 | 量程 | 大金可映射 |
|---|---|---|---|---|---|
| 温度 | `3.1001` | `0x4C01` | float | −30 ~ 100 ℃ | HDC1080 |
| 湿度 | `3.1008` | `0x4C08` | float | 0 ~ 100 %（步进 0.1） | HDC1080 |
| AQI | `3.1028` | `0x4C1C` | uint16 | **0 ~ 600** | PM2.5 折算 |
| CO₂ | `3.1029` | `0x4C1D` | uint16 | 0 ~ 8000 ppm | CM1106 |
| 甲醛 | `3.1030` | `0x4C1E` | float | 0 ~ 2 mg/m³（步进 0.01） | 仅 AB 版 ZE08-CH2O |
| TVOC | `3.1031` | `0x4C1F` | float | 0 ~ 2 mg/m³（步进 0.01） | TGS2602 / SGP30 |

`eid = 0x4000 | (siid << 10) | (piid - 1000)`，六个属性都是 `notify,read`。

> 树色**没有 PM2.5 槽位**：PM2.5 只能折算成 AQI 上报（见 6.2）。这是换树色唯一的硬损失。

### 6.2 PM2.5 → AQI（HJ 633-2012 分段）

| PM2.5 (µg/m³, 24h) | 0 | 35 | 75 | 115 | 150 | 250 | 350 | 500 |
|---|---|---|---|---|---|---|---|---|
| IAQI | 0 | 50 | 100 | 150 | 200 | 300 | 400 | 500 |

区间内线性插值；`>500` 直接夹到树色上限 **600**（发 501+ 的原始 IAQI，App 侧会显示异常）。

### 6.3 气体属性的两个坑

1. **必须高密度连发**：TVOC / 甲醛不是"发一帧就完"，要单槽满密度连发（**180 帧 × 400 ms**）再补发 45 s，否则云端不落库。
2. **落库有延迟**：米家对气体属性有 2~3 分钟聚合，绑完立刻看是空的属正常，等 3~5 分钟再刷新页面。

### 6.4 与 3 Pro 的选型对照

| | 3 Pro `0x9AB9` | 树色 `0x6651` |
|---|---|---|
| 槽位 | 4 | 6 |
| 能上云 | 温 / 湿 / CO₂ / 电量 | 温 / 湿 / AQI / CO₂ / 甲醛 / TVOC |
| PM2.5 | ❌ | ⚠️ 仅折算为 AQI |
| 空调控制 | ❌ | ❌ |
| 额外成本 | 无 | 需实现 AQI 折算 + 气体连发时序 |

一句话：**传感器 ≤ 3 个用 3 Pro，> 3 个用树色。**

### 6.5 现成实现

| 项目 | 差异 |
|---|---|
| [`Van64-A/airm_daikin_ss006`](https://github.com/Van64-A/airm_daikin_ss006) | AA / AB 双工程；PM2.5→AQI 国标分段 + TVOC 单位换算；`test_air_convert.py` 覆盖分段边界 |
| [`dasoumao/daikin-shuse`](https://github.com/dasoumao/daikin-shuse) | 基于上游 `esp32/airm_adv` 融合大金驱动；SGP30 绝对湿度补偿 + 12h NVS 基线；带网页 OTA / 标定 |

两者都复用本仓 `esp32/airm_adv` 的树色档案与 MiBeacon v5 编码，差异主要在传感器驱动与折算系数。

> 顺带：树色的 `siid 4` 是 `urn:shuse-spec:service:fuction`（`dev-type` / `light-buzz-switch` / `battery-level` / `charging-status`），属「FE95 内私有 siid、属性 `access` 为空」的典型样本 —— 对应 [vendor-private-extensions.md](vendor-private-extensions.md) 的 Tier 1。

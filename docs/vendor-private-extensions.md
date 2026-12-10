# 厂商私有扩展图谱（私有 GATT / 私有 Spec / 带外通道）

> 基于仓库现有 41 台设备、[spec 快照](spec-snapshots/) 与已逆向固件/协议分析整理。
> 目的：把「各厂商怎么在米家标准框架之外塞私有逻辑」系统化，方便后续接新设备时快速定型、少走弯路。

---

## 一、四层架构分类

米家设备并非只有「标准 `miot-spec-v2` 走 `0x001A/0x001B`」一种做法。纵观仓库内已分析的设备，厂商私有扩展按**通道位置与加密方式**清晰分成四层：

| 层级 | 通道形态 | 典型代表 | 加密方式 | 适用场景 |
|---|---|---|---|---|
| **Tier 1** | **`0xFE95` 标准 spec 通道内的高位私有 `siid`**（`urn:<vendor>-spec:service:*`） | 云麦体脂秤 S400 / 领普人体存在 / 仁和家雷达 / 保温杯 | **复用 MiOT `k61`（AES-CCM）**，无需自造加密 | 结构化配置、多用户同步、复杂状态机 |
| **Tier 2** | **`0xFE95` 服务内追加私有特征值** | 小米标签打印机（`printer_label_adv`, `0x34FE`） | **自造帧 + 硬编码对称密钥**（AES-128-CBC + CRC32） | 大块二进制/点阵流，绕开 spec 256B/帧限制 |
| **Tier 3** | **`0xFE95` 之外独立 128-bit 私有 GATT 服务** | 秒秒测 CO2（`ebe0ccb0`）/ 夜灯 2（NUS `6E400001`） | **明文二进制 / 明文 JSON 文本**（依赖 BLE 链路） | 高频本地读数、老芯片串口透传迁移 |
| **Tier 4** | **`0xFE95` 绑定后切换带外经典蓝牙 SPP**（BR/EDR `00001101`） | 小米口袋照片打印机 Pro（`ricott`, `0x5F6D`） | **自造 `0x7E` 帧 + DH 密钥协商（AES-128-ECB / RC4）** | 高带宽文件/照片传输（BLE 吞吐不够） |

---

## 二、逐设备实测对照表（含 H5 会话保护）

| 设备 / 工程 | Model / PID | 私有通道 / `siid` | Spec 快照特征 | 加密 / 密钥 | 受 `0x0010` 会话保护？(H5) | 数据格式 |
|---|---|---|---|---|---|---|
| **云麦体脂秤 S400**<br>`esp32/scale_adv` | `yunmai.scales.ms103`<br>`yunmai.scales.s400ss`<br>`0x30D9` | `0xFE95` (`001A/001B`)<br>`urn:yunmai-spec` 占 **`siid 6/8/9/10/13/14`** | `siid 11` 为 `000078B4` (`customized-service-for-ble`) | 复用 `ag2` + `k61` | ✅ **是**（依赖 `0x0010` LOGIN 派生的 `k61`） | TLV / JSON（如 `13.1 sync` 入参用户档案、`8.2` 28B 体脂包） |
| **领普人体存在 ES2 / ES3**<br>`esp32/multi_dev` | `linp-es2` / `linp-es3` | `0xFE95` (`001A/001B`)<br>`urn:linp-spec:service:conn-info:00007801` 占 **`siid 6`** | **`siid 5`** 固定为 `000078B4` (`piid 1018`)；`es3b` 电池款仅留空壳 `siid 5` | 复用 `ag2` + `k61` | ✅ **是**（走 `k61` 会话通道） | `siid 6` 下 21 个属性（雷达门限/能量/分区/命令） |
| **领普无线开关温湿度 KS2**<br>`esp32/ks2_adv` | `linp-ks2bb` | `0xFE95` (`001A/001B`)<br>`urn:linp-spec:service:vendor:00007801` 占 **`siid 6`** | **`siid 5`** 固定为 `000078B0`（`1012/1013/1014/1028` 按键事件） | 复用 `ag2` + `k61` | ✅ **是**（走 `k61` 会话通道） | `6.1 mode`、`6.2 temp-c-f` |
| **仁和家人体存在 L730D** | `rhj-l730d` | `0xFE95` (`001A/001B`)<br>`urn:rhj-spec:service:radar-range:00007801` 占 **`siid 6`** | 与领普同属 `occupancy-sensor` (`0000A0BF`)，独立撞上 `siid 6` + `00007801` | 复用 `ag2` + `k61` | ✅ **是**（走 `k61` 会话通道） | `6.1..6.6`（距离/最大探测距离/开关灯控制） |
| **保温杯**<br>`esp32/cup_adv` | `bwlife-cup-01` | `0xFE95` (`001A/001B`)<br>`urn:bwlife-spec` 占 **`siid 2..5`** | 全服务用拼音缩写命名：`ystx`/`czsb`/`ztxs`/`whs`（`00007801~7804`） | 复用 `ag2` + `k61` | ✅ **是**（走 `k61` 会话通道） | 饮水提醒(`siid 2`)、找杯(`siid 3`)、水温电量(`siid 4`)、定时(`siid 5`) |
| **YBB 颈椎按摩仪 v2**<br>`esp32/massager_ybb_adv` | `ybb.magic_touch.jz`<br>`0x3AC1` | `0xFE95` (`001A/001B`)<br>`urn:ybb-spec:service:massage` 占 **`siid 4`** | 标准 `siid 2/3` 为空，业务全在 `siid 4` (`4.1`~`4.6`) | 复用 `ag2` + `k61` | ✅ **是**（走 `k61` 会话通道） | 开关(`4.1`)、模式(`4.2`)、加热(`4.4`)、定时(`4.5`)、档位(`4.6`) |
| **Smooky 智能跳绳**<br>`esp32/jmprope_ts43_adv` | `smooky.jmprope.ts43`<br>`0x3351` | `0xFE95` (`001A/001B`)<br>`urn:smooky-spec` 占 **`siid 4/5`** | 标准 `siid 2/3`（跳绳/电量）+ 私有 `siid 4` (`unixtime`) / `siid 5` (`other`) | 复用 `ag2` + `k61` | ✅ **是**（走 `k61` 会话通道） | 对时(`4.1`)、模式(`5.1`)、时间戳(`5.2`)、速度(`5.3`)、绊绳/连跳(`5.4/5.5`) |
| **小米标签打印机**<br>`esp32/printer_label_adv` | `xiaomi.printer.label`<br>`0x34FE` | `0xFE95` 内扩至 **14 条特征**：新增 **`001F`** (Write-NoRsp) / **`0020`** (Notify) | `2.2 source-material` 仅作状态字串，**打印完全不在 spec 里** | **硬编码 AES-128-CBC**（Key `99B82943...` / IV `0001020F...`）+ **zlib CRC32**（init `0x76953521`） | ⚠️ **模拟固件未拦截**（`gatt_miot.c` L252–261 `001F` 未查 `miot_auth_is_logged_in`）；**真机是否放行待 E1/E2 实测** | 外帧 `A3 20 <len> <密文> <CRC32>`，内指令 `11 <grp> <cmd>`；心跳 `A3 00` 明文 TLV |
| **秒秒测 CO2 检测仪**<br>`esp32/miao_co2_adv` | `miaomiaoce.airm.co2`<br>`0x6BDF` (MHO-H413) | 独立 128-bit 服务 **`ebe0ccb0-7a0a-4b0c-8a1a-6ff2997da3a6`** | `_spec_miaomiaoce-co2.json` 里 **`siid 6` (Alarm) / `siid 7` (Indicator Light) 为空壳** | **明文二进制**（无应用层加密） | ❌ **否**（独立 GATT，不走 `k61`，模拟固件未门控登录态） | `ebe0ccc1` 7B 实时读数、`ebe0ccb1` 10B 报警/LED 配置、`ccb7` 对时、`ccbe` 温标、`ccc4` 电量 |
| **米家夜灯 2**<br>`esp32/nightl2_adv` | `philips.light.nlight`<br>`0x03DD` (MUE4094RT) | legacy `0xFE95` 绑定 + `ag2 mng` 握手后，切 **NUS `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`** | 不走标准 spec 详情页 | **明文 ASCII**（`6E400002` RX / `6E400003` TX） | ❌ **否**（不吃 `k61` 会话密钥，明文命令） | `get_prop ...`、`set_bright 58`、`set_dur`、`apply_fixed_scene` |
| **小米口袋照片打印机 Pro**<br>`esp32/printer_ricott_adv` | `xiaomi.printer.ricott`<br>`0x5F6D`（汉图代工） | BLE `0xFE95` 绑定后，切 **BR/EDR RFCOMM SPP `00001101`**（ch1，另有 iAP2 ch22 / WeChat ch23） | `_spec_xiaomi-ricott.json` 仅 `siid 1` + **空壳 `siid 5` (Battery)** | `encType=0` 明文 / `4` 米家 RC4 / **`5` DH 协商 + AES-128-ECB**（`channel=255`） | ❌ **不吃 `0x0010` `k61`**（切到 SPP 后独立跑 DH + AES-128-ECB） | `0x7E` 定界帧（`0x64` v1.01, `channelId` 1/2/3/4/255），详见 [ricott-print-protocol-analysis.md](ricott-print-protocol-analysis.md) |

> **关于 H5 与 E1/E2 验证边界**：
> 上表 `printer_label` 的 H5 结论当前基于模拟固件源码审查（`esp32/printer_label_adv/main/gatt_miot.c` 第 252–261 行未检查 `miot_auth_is_logged_in(s_auth)`）；**真机是否允许「未建 `0x0010` 会话直接重放/写入 `0x001F`」需待真机连接后执行 E1/E2 实验定论**。

---

## 三、规律总结（从 41 台设备里提炼出的经验法则）

### 1. Spec 快照里的「空壳 `siid`」是私有通道的第一信号
当 `docs/spec-snapshots/_spec_*.json` 里出现 `properties: []`、`actions: []`、`events: []` 的空服务时，通常意味着**该功能被移到了私有通道或带外链路**：
- `miaomiaoce-co2`：`siid 6` (Alarm) / `siid 7` (Indicator Light) 为空壳 → 实际配置与本地读数全在 `ebe0ccb0` 私有 GATT（`ebe0ccb1`/`ebe0ccc1`）。
- `xiaomi-ricott`：`siid 5` (Battery) 为空壳 → 实际状态与打印全在 BR/EDR SPP `00001101`。
- `linp-es3b`：`siid 5` (`000078B4`) 为空壳且删掉了 `siid 6` → 电池版将大部分雷达在线调试参数裁剪，仅靠广播上报。

### 2. 自定义 `siid` 段的厂商/品类习惯
- **同品类高度趋同**：雷达人体存在传感器（领普 `linp-es2/es3` 与仁和家 `rhj-l730d`）虽然分属不同厂商，但都不约而同把私有雷达参数放在 **`siid 6`**、service ID `00007801`。
- **领普家族固定模板**：`siid 5` 固定放米家 BLE 辅助标准服务（`000078B4` 或 `000078B0`），`siid 6` 固定放 `urn:linp-spec:service:*:00007801`。
- **云麦家族重度扩展**：标准 `siid 1..5` 之外，用 `siid 6/8/9/10/13/14` 承接完整业务栈（用户表、实时/离线称重、工作模式、同步信息、取消分享），`siid 11` 挂 `000078B4` 承载二进制体脂事件（`11.1022`）。
- **中小 ODM 的全私有流派**：如 `bwlife-cup-01` 直接从 `siid 2` 起全部使用 `urn:bwlife-spec` 拼音缩写服务（`ystx` 饮水提醒、`czsb` 查找水杯、`ztxs` 状态显示、`whs`），几乎不复用 `miot-spec-v2` 标准服务。

### 3. 私有加密：复用 vs 自造 vs 裸奔
- **优先复用 MiOT `k61`（最省事）**：只要走得通 `0x001A/0x001B` 的 `ag2` 通道，哪怕是私有 `urn:<vendor>-spec`，加解密也完全由 SDK 的 `miot_spec` + `miot_ag2` 接管，固件零额外密码学代码。
- **硬编码对称密钥（打印机类常见）**：`printer_label` 在 `0xFE95` 内加 `001F/0020` 后，用固定 AES-128-CBC Key/IV + 自定义初值 CRC32 封包——优点是固件实现简单，缺点是一旦插件反编译出固定密钥即全系通用。
- **独立 DH 密钥协商（高带宽外设）**：`ricott` 切到经典蓝牙 SPP 后无法复用 BLE 的 `k61` 会话密钥，因此在 `channel=255` 上单独跑了一套 `16..19` DH 握手推导 AES-128-ECB 会话密钥，完全脱离云端密钥体系。
- **裸奔明文（传感器/老灯具）**：`miao_co2` 的 `ebe0ccb0`（字节序打包）和 `nightl2` 的 NUS `6E400001`（ASCII 文本）均无应用层加密，直接依赖 BLE 建链后的短时交互或传统芯片串口透传方案。

---

## 四、接新设备时的排查决策树

1. **先抓 `miot-spec` 快照**
   - 有 `urn:<vendor>-spec:service:*` 且属性/动作齐全 → **Tier 1**，直接按 `siid/piid/aiid` 写进 `miot_prop_t` 属性表即可。
   - 出现空壳服务（`props: []`）或核心功能（如打印、报警设置、实时流）在 spec 里完全缺失 → 继续看 GATT 与插件。
2. **用 nRF Connect / `gatttool` 扫完整 GATT 表**
   - `0xFE95` 下特征值超过标准 12 条（出现 `001F/0020` 等未知特征） → **Tier 2**，重点抓写入帧头（如 `A3 20` / `A3 00`）并反编译插件对应加密/校验函数。
   - 存在独立 128-bit 服务（如 `ebe0ccb0-...` 或 NUS `6E400001-...`） → **Tier 3**，优先按明文二进制或 ASCII JSON/文本试探读写特征。
3. **GATT 里啥都没有，但设备还能干重活（打印/传图/固件大包）**
   - 检查蓝牙经典模式（BR/EDR）SDP 服务列表，确认是否挂了 SPP `00001101` → **Tier 4**，参考 [ricott-print-protocol-analysis.md](ricott-print-protocol-analysis.md) 抓 RFCOMM 帧头与握手通道。

# 新设备 AI 解析与接入指南（New-Device Agent Playbook）

> **目标**：让任何人把「型号 / PID / `miot-spec` / 抓包文件」交给 AI（Claude Code / Cursor / Codex / Antigravity），即可按标准流水线完成：**协议定型 → 选骨架改代码 → 写入回归用例 → 编译烧录与真机排障**。

---

## 一、直接复制给 AI 的开箱 Prompt

### 场景 A：已知型号 / PID / `miot-spec`（最常见）

```text
请先阅读 AGENTS.md、docs/new-device-agent-guide.md 和 docs/vendor-private-extensions.md。
我要新增一台设备：
- 设备名称：<例如：XX 智能香薰机>
- Model / Spec：<例如：vendor.diffuser.xxx>
- PID：<例如：0x1234（若未知请先告诉我怎么用 nRF Connect 从 0xFE95 扫出来）>
- Spec 快照：<粘贴 docs/spec-snapshots/ 路径或 JSON 内容>

请按指南完成：
1. 判断通道类型（MiBeacon 广播 / Spec GATT / 私有扩展 Tier 1~4）与对应最小工程模板；
2. 列出所有 siid.piid / eid 对象号、数据类型、权限坑位与 MAC 派生值；
3. 在 esp32/<new_dev>_adv/ 创建独立工程并编译检查；
4. 在 test/fixtures/ 新增对应 .cap 回归用例，跑通 ctest 与 tools/replay_matrix.py。
```

### 场景 B：我有真机 `btsnoop_hci.log` / `.pcap` 抓包

```text
请先阅读 docs/new-device-agent-guide.md 与 docs/vendor-private-extensions.md。
我抓到了一份真机蓝牙日志：<path/to/btsnoop_hci.log>
请先用 tools/btsnoop_parse.py 和 tools/replay_matrix.py --pcap 解析里面的：
1. 0xFE95 广播帧（PID / MAC / FC / AuthMode）；
2. 0xFE95 服务下的特征列表（是否超过标准 12 条，有没有 001F/0020）；
3. 是否存在独立 128-bit 服务（如 ebe0ccb0 / 6E400001 NUS）或空壳 siid；
4. 输出该设备的协议定型报告与接入方案。
```

---

## 二、AI 执行 5 步流水线

### Step 0：硬红线（任何步骤不得违反）
1. **禁止伪造/硬编码 `did`**：`did` 只能由云端在 `REGISTER` 阶段下发，写死必报 `104,did=...`。
2. **禁止使用海外 PID**：必须用国区真实 PID（如温湿度计 3 mini 国区 `0x55B5`，非海外 `0x5BEA`）。
3. **禁止建议 Hook / Xposed / Magisk / LSPatch**：所有逻辑只在设备端实现，用户侧只用官方原版米家 App。
4. **禁止靠猜编造 PID / 对象号 / 数据类型**：所有字段必须来自 `miot-spec` 快照、真机抓包或插件字典。

---

### Step 1：信息收集与通道定型（1 分钟定架构）

先收集两份输入：
1. **PID**：用手机 `nRF Connect` 扫目标设备广播，取 `0xFE95` Service Data 第 3~4 字节（小端），例如 `70 28 eb 06 ...` → `PID = 0x06EB`。
2. **Spec 快照**：保存到 `docs/spec-snapshots/_spec_<vendor>-<model>.json`。

然后对照 [vendor-private-extensions.md](vendor-private-extensions.md) 决定走哪条路：

| 特征信号 | 通道定型 | 参考工程骨架 |
|---|---|---|
| 纯传感器 / 按键 / 电池供电，需网关自动上云 | **MiBeacon v5 广播 / 事件型** | `esp32/door_adv`（基础广播）<br>`esp32/ks2_adv`（多槽轮播 + 按键事件） |
| 有复杂开关/滑块/模式设置，直连手机控制 | **标准 Spec GATT 型**（12 特征 `0xFE95` + `8192` 栈） | `esp32/thermo_gatt`（最简注释全）<br>`esp32/thermo_m76_adv` / `humid_h10p_adv`（含登录后 `150ms` 补推 3 拍解灰） |
| Spec 出现 `urn:<vendor>-spec` 高位 `siid`（如 `siid 6/8/13`） | **Tier 1 私有 Spec**（仍走 `0x001A/0x001B` `k61` 加密） | `esp32/scale_adv` / `esp32/cup_adv` / `esp32/occ_pop2_adv` |
| `0xFE95` 超过 12 条特征（如 `001F/0020`），或核心功能不在 Spec | **Tier 2 私有特征** | `esp32/printer_label_adv` |
| Spec 某服务为空壳 `props: []`，且存在独立 128-bit 服务 | **Tier 3 独立 GATT** | `esp32/miao_co2_adv`（`ebe0ccb0`）<br>`esp32/nightl2_adv`（NUS `6E400001`） |
| 需要高带宽传图/文件，且挂了 BR/EDR `00001101` | **Tier 4 经典蓝牙 SPP** | `docs/ricott-print-protocol-analysis.md` |
| 需要云端下行 / 小爱语音控制 | **官方 Mesh 拆机模组 + MCU 串口** / 红外 | `esp32/mcu_uart` / `esp32/ir_bus` |

---

### Step 2：防踩坑校验清单（90% 的 bug 都出在这 6 项）

AI 生成属性表或广播对象前，必须逐条核对：

1. **新式 MiBeacon 对象号公式**：
   - `eid = 0x4000 | (siid << 10) | (piid - 1000)`（例如 `2.1001` → `0x4801`，`4.1003` → `0x5003`）。
   - **严禁照抄同族旧型号对象号**，必须按当前设备 spec 逐条核对。
2. **载荷数据类型与 Spec 枚举严格一致**：
   - Spec 写 `enum`（如门窗 3 电量 `0/1`、人感存在 `0/1` vs POP2 `0..7`），不能按百分比 `uint8 95` 发送，否则网关静默丢帧。
   - 温度注意 `int16`（0.1℃）与 `float32`（℃）的区别；花花草草光照 `0x1007` 是 3 字节 `uint24`。
3. **MiBeacon 一帧一对象**：
   - 单帧载荷超 26B 会返回 `rc=-2`；多属性设备（如温湿度+电量+CO2）必须逐帧轮播。
4. **App 隐式写权限与事务解灰（Spec 设备必查）**：
   - 某些设备 spec 把档位标成 `R`，但 App 插件仍会下发 `SET`（如 `kettle_adv` `3.3`、`diffuser_adv`），需注册为 `RW`。
   - 若设备页打开后按钮全灰或 `SET` 一次就卡死，参考 `thermo_m76_adv` / `humid_h10p_adv`：登录后延迟 `150ms` 补推 3 拍全量属性，`SET` 后延迟 `300ms` 主动回推最新状态。
5. **MAC 地址与 NVS 命名空间必须独立**：
   - 严禁多个工程共用同一个派生 MAC，否则米家会按 MAC 去重导致「扫不到」或串档。
   - `FCNT_BOOT_JUMP = 20000` + 关键事件落盘，防止重启后 `fcnt` 回退被网关当成重放丢弃。
6. **GATT 特征集必须完整 12 条**：
   - 复杂设备与新版 App 必须注册完整 12 条 `0xFE95` 特征（`0001..001B`）并配 `HOST_TASK_STACK_SIZE=8192`。

---

### Step 3：克隆骨架并生成最小工程

1. 复制选定的模板目录到 `esp32/<new_dev>_adv/`（不要改 `multi_dev` 除非明确要加进切换表）。
2. 只改 4 处核心配置：
   - `PID` 与扫描名 / `model`
   - 派生 MAC 与独立 `NVS` namespace
   - `miot_prop_t` 属性表 / MiBeacon 对象轮播表
   - 若是私有扩展（Tier 2/3），补上对应 GATT 服务表与回调函数

---

### Step 4：加入回放矩阵 & 跑通本地 CI（烧录前必跑）

1. 在 `test/fixtures/` 新增 `<NN>_<new_dev>.cap`，至少覆盖：
   - 广播型：`ADV_V5_BUILD` 覆盖所有 `pid` + `obj_id` + 载荷类型
   - Spec 型：`SPEC_SET_PARSE` + `SPEC_PROP_BUILD` 覆盖核心可控/上报属性
2. 若手里有真机抓包，把原始 `.pcap` / `btsnoop_hci.log` 放入 `test/captures/` 并运行：
   ```bash
   python tools/replay_matrix.py --pcap test/captures/<your_file.log>
   ```
3. 运行完整回归门禁：
   ```bash
   cmake -B build && cmake --build build
   ctest --test-dir build -R "^(psk|adv_probe|spec_set|replay)$" --no-tests=error --output-on-failure
   python tools/replay_matrix.py --strict
   ```

---

### Step 5：烧录与真机排障速查

```bash
cd esp32/<new_dev>_adv
idf.py set-target esp32c3
idf.py build
idf.py -p COM5 erase-flash flash monitor
```

| 串口 / App 现象 | 根因 | 处理 |
|---|---|---|
| App 扫不到设备 | MAC 撞号 / 未绑定帧缺 `Capability` / `registered=1` | 换派生 MAC，检查 `miot_beacon_frame_hello` |
| `104,did=...` 绑定失败 | 固件写死假 `did`，或 PID 非国区 | 擦除 NVS（`erase-flash`），核对国区 PID |
| Android 重烧后 `status 133` | 手机缓存了旧 GATT 服务表 | 手机开关一次蓝牙后重连 |
| 打开页面全部按钮为灰 / 点不动 | 登录后缺少初始全量属性回推 | 加 `150ms` 延迟补推 + `SET` 后 `300ms` 回推 |
| 网关收不到广播、云端一直 `--` | App 详情页开着占住了 BLE 连接 | 退出 App 设备页再观察，或检查 `eid` 公式与类型 |

更多细节见 [docs/troubleshooting.md](troubleshooting.md) 与 [docs/testing.md](testing.md)。

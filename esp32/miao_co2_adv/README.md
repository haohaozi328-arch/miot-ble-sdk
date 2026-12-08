# miao_co2_adv — 秒秒测二氧化碳检测仪（轻享版）

**产品**：秒秒测二氧化碳检测仪（轻享版），型号 MHO-H413
**官方**：`miaomiaoce.airm.co2` · PID **27615 = `0x6BDF`** · 蓝牙（需蓝牙 Mesh 网关）· 2025-10 发布
**形态**：广播（MiBeacon v5）+ GATT 双通路，同 [`airm_adv`](../airm_adv) 骨架

## spec（miaomiaoce-co2:1，快照在 `docs/spec-snapshots/_spec_miaomiaoce-co2.json`）

| 属性 | spec | 类型/range | 广播对象号 | GATT |
|---|---|---|---|---|
| 温度 | 3.1001 | float，[-30,100,0.1] ℃ | `0x4C01` f32 | ✅ R |
| 湿度 | 3.1008 | float，[0,100,1] % | `0x4C08` f32 | ✅ R |
| CO₂ | 3.1029 | uint16，[400,5000,100] ppm | `0x4C1D` u16 | ✅ R |
| 电量 | 4.1003 | uint8，[0,100,1] % | `0x5003` u8（备选 0x100A，串口 `objbatt` 换） | ✅ R |

对象号公式：`eid = 0x4000 | (siid<<10) | (piid % 1000)`（ES3 实测验证）。
这台是标准 MIoT spec 电池服务（4.1003），与树色 SS006 的私有 4.3 不同；
spec 里 `access=[notify,read]` 双通道齐全，电量应可经网关归档——**待实测确认**。

siid 6（报警）/ siid 7（指示灯）在官方 spec 中无属性；siid 1 是字符串设备信息，均未实现。

## 用法

- 米家 App → + → 添加设备 → 点 MHO-H413 → 绑定
- 串口命令：`temp <x>` `hum <x>` `co2 <x>`（400~5000 自动截断）`batt <x>` `fire <slot>` `info` `objbatt <hex>` `factory`
- 短按 BOOT：温→湿→CO₂→电量 四槽轮换触发事件帧（400ms×3 连发）
- 空闲每 6s 轮播一槽；长按 BOOT 5s = 恢复出厂
- MAC 派生 `0x82:0x07`（空中 …:82:09），与树色工程错开
- fcnt 上电跳 20000，防网关按计数判重丢帧（树色 9706842 教训）

## 状态

⏳ **代码完成，未编译烧录，未实机验证**——等待指令烧录后走 米家发现→绑定→页面数据 流程。

# 黑白生活智能保温杯固件 —— ESP32-C3

`bwlife.cup.01` / PID **0x4024**（pdid 16420）的米家 BLE 广播固件，
从 `occ_es3_adv`（领普 ES3）派生。

- miot-spec：`urn:miot-spec-v2:device:cup:0000A086:bwlife-01:1`（released v1，发布 2023-11）
- 官方产品库：产品 ID 16420，厂商黑白生活（B&WLIFE，小米保温杯生态链），协议=蓝牙、需网关
- ⚠️ **未实测**——还没有真机对照验证，实测通过后才提交 README 设备表

## 对象表

spec 的 piid 是 1/2/3 这类小值（不是 ES3 的 1078 大值），对象号公式退化为
`eid = 0x4000 | (siid<<10) | piid`（同温湿度计 3 mini 的 `0x4C01` 先例）：

| 对象号 | spec | 类型 | 说明 |
|---|---|---|---|
| `0x5001` | 4.1 water-temperature | u8 ℃ | 轮播 + 按键/串口触发 |
| `0x5002` | 4.2 battery-level | u8 % | 轮播 |
| `0x5003` | 4.3 timestamp | u32 | 轮播（固件暂发 uptime 秒占位） |
| `0x100A` | 电量标准对象 | u8 % | 保险轮播（ES3 实测网关认标准对象） |
| `0x4801` | 2.1 switch-one 饮水提醒开关 | u8 | 绑定后 spec 通道读写 |

其余 spec 属性（2.7~2.12 六个提醒时间段 string、5.1 恒温开关 bool、5.2 恒温时间
string、3 czsb）留待绑定成功后按 App 下行帧实测补齐——尤其提醒时间段是 string
格式，编码方式未知。

## 编译 / 烧录

```bash
cd esp32/cup_adv
./build_cup.sh                # Docker IDF v6.0 编译
./build_cup.sh flash COM6     # 编译 + 烧录（宿主机 esptool，别 erase-flash）
```

## 米家添加

1. 米家 App → 我的 → 添加设备 / 右上角 + → 附近设备
2. 应出现「黑白生活智能保温杯」→ 绑定
3. 绑定成功后串口 `info` 看 bound=1，设备页应显示水温大数字

## 验证清单（实测记录用）

- [ ] App 扫描能否出现「黑白生活智能保温杯」（PID 0x4024 命中）
- [ ] 绑定是否成功（标准 ECDH，authMode=2）
- [ ] 设备页水温数字是否出现（0x5001）
- [ ] 电量显示（0x5002 或 0x100A）
- [ ] 饮水提醒/恒温设置项是否可进（App 是否尝试连接写 spec）
- [ ] 串口 `temp 65` → 设备页数字变化（双向闭环）

## 已知风险

1. **对象号公式是推断**：小 piid spec 的 eid 拼法只有温湿度计 3 mini 一个先例，
   若 App 页面不显示水温，第一步抓网关侧确认真机 4.1 的实际对象号
2. **hello 帧 authMode=2**（标准认证）：黑白生活是生态链厂商，产品发布 2023-11，
   大概率标准认证；若绑定走 legacy PSK，需换 `wx08zm_gatt` 的 PSK 形态
3. 广播名 `BWLCUP` 是占位，米家列表显示名由云端产品档案决定，不影响绑定

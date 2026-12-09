/**
 * @file main.c
 * @brief 大金 BRY88AA151K / AB151K → 米家 MiBeacon v5 桥接示例（基于 3 Pro 0x9AB9）
 *
 * 适用场景：大金空气传感器（BRY88AA151K / BRY88AB151K，内置 ESP32 + CM1106
 * CO2 + HDC1080 温湿度 + PM2.5），将温湿度 / CO2 映射到米家温湿度计 3 Pro
 * （MJWSD07MMC / PID 0x9AB9），免写米家插件即可在米家 App、小爱语音与自动化中使用。
 *
 * 槽位与上云硬边界（详见 docs/daikin-mibeacon-limits.md）：
 *   1. 3 Pro (0x9AB9) 只有 4 个 MiBeacon 槽位：
 *        - 0x5C01  温度 float32 ℃
 *        - 0x5C02  湿度 uint8 %
 *        - 0x601D  CO2  uint16 ppm
 *        - 0x100A  电量 uint8 %（桥接设备固定填 100）
 *   2. 大金面板若还带有 PM2.5 / TVOC / 开关 / 设定温度，3 Pro 档案无法承载，
 *      强塞自定义对象会被蓝牙网关静默丢弃；多环境量请改用 airm_adv (0x6651)。
 *   3. MiBeacon 广播仅支持上行上报，不支持米家 App / 小爱反向控制空调开关/模式。
 *   4. 单帧 31B 上限下 4 对象装不下，必须分 3 帧轮播；重启后 fcnt 须单调递增
 *      （建议加 FCNT_BOOT_JUMP=20000），否则网关按重放判重丢帧。
 */
#include "../util.h"
#include "miot_ble/miot_beacon.h"

/* 模拟从大金 BRY88AA151K / AB151K Modbus 寄存器读到的室内机状态 */
typedef struct {
    float    temp_c;      /* 回风/室内温度 ℃ -> 映射 0x5C01 */
    uint8_t  hum_pct;     /* 室内湿度 %      -> 映射 0x5C02 */
    uint16_t co2_ppm;     /* CO2 浓度 ppm    -> 映射 0x601D */
    uint16_t pm25_ugm3;   /* PM2.5（3 Pro 无此槽位，仅作边界演示，不会上云） */
    uint8_t  ac_power;    /* 空调开关（MiBeacon 无下行控制，不会上云） */
} daikin_bry_state_t;

int main(void)
{
    printf("== Daikin BRY88AA151K/AB151K -> MiBeacon v5 (MJWSD07MMC 0x9AB9) ==\n\n");

    /* 1. 绑定后持久化到 NVS 的身份参数（示例使用虚拟 MAC 与 beacon_key） */
    miot_beacon_cfg_t cfg = {
        .pid     = 0x9AB9, /* 米家智能温湿度计 3 Pro 国区 PID */
        .mac_air = { 0x45, 0x33, 0x5E, 0x2A, 0x11, 0xC8 },
    };
    for (int i = 0; i < 16; i++) cfg.beacon_key[i] = (uint8_t)(0xB0 + i);

    /* 2. 重启时跳过 20000，防止蓝牙网关按 32 位 frame_cnt 判重丢帧 */
    uint32_t fcnt = 20000u;

    /* 3. 大金侧采集到的实时状态 */
    daikin_bry_state_t dk = {
        .temp_c    = 24.6f,
        .hum_pct   = 52,
        .co2_ppm   = 640,
        .pm25_ugm3 = 18,  /* 3 Pro 无 PM2.5 槽位，不进广播 */
        .ac_power  = 1,   /* MiBeacon 无控制下行，不进广播 */
    };
    (void)dk.pm25_ugm3;
    (void)dk.ac_power;

    uint8_t objs[16];
    uint8_t frame[31];

    /* 槽位 1+2：温度(0x5C01, 4B float) + 湿度(0x5C02, 1B u8) */
    size_t n = miot_beacon_obj_f32(objs, MB_OBJ_TEMP_F32_5C, dk.temp_c);
    n += miot_beacon_obj_u8(objs + n, MB_OBJ_HUM_U8_5C, dk.hum_pct);
    int flen = miot_beacon_frame_v5(&cfg, ++fcnt, objs, n, frame, sizeof(frame));
    show_frame("-- slot 0: temp + hum", frame, flen);

    /* 槽位 3：CO2(0x601D, 2B u16) */
    n = miot_beacon_obj_u16(objs, MB_OBJ_CO2_U16, dk.co2_ppm);
    flen = miot_beacon_frame_v5(&cfg, ++fcnt, objs, n, frame, sizeof(frame));
    show_frame("-- slot 1: co2", frame, flen);

    /* 槽位 4：电量(0x100A, 1B u8)，常电桥接固定报 100% */
    n = miot_beacon_obj_u8(objs, MB_OBJ_BATTERY, 100);
    flen = miot_beacon_frame_v5(&cfg, ++fcnt, objs, n, frame, sizeof(frame));
    show_frame("-- slot 2: battery 100%", frame, flen);

    return 0;
}

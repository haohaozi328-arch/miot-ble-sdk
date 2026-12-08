/**
 * @file app_main.c
 * @brief 秒秒测二氧化碳检测仪（轻享版）（miaomiaoce.airm.co2 / PID 0x6BDF）—— 小白版最小固件
 *
 * ─────────────────────────────────────────────────────────────────────
 * ① 被米家 App 发现并绑定（0xFE95 + 标准认证，见 gatt_miot.c）
 * ② 串口改温度/湿度/CO2/电量，短按轮换触发事件帧
 * ③ 空闲每 6 秒四槽轮播（温→湿→CO2→电量），网关随时有最新值
 *
 * 长按 BOOT 5 秒 = 恢复出厂。
 *
 * 官方 spec（air-monitor miaomiaoce-co2:1，2026-12-07 快照 _miao_co2_spec.json）：
 *   3.1001 温度 float   access=[notify,read] range [-30,100,0.1]
 *   3.1008 湿度 float   access=[notify,read] range [0,100,1]
 *   3.1029 CO2  uint16  access=[notify,read] range [400,5000,100] ppm
 *   4.1003 电量 uint8   access=[notify,read] range [0,100,1]
 *   （siid 1 是字符串设备信息；siid 6 报警 / 7 指示灯在 spec 里无属性，略）
 *
 * ★标准新式 spec（air-monitor），eid 公式（ES3 实测验证）：
 *   eid = 0x4000 | (siid<<10) | (piid % 1000)
 *   温度 3.1001 float  → 0x4C01   （与树色 SS006 同号，同品类同公式）
 *   湿度 3.1008 float  → 0x4C08
 *   CO2  3.1029 uint16 → 0x4C1D
 *   电量 4.1003 uint8  → 0x5003   （标准 spec 电池服务，与树色私有 4.3 不同）
 *   电量若网关不认，串口 objbatt 换 0x100A 标准电量对象再试。
 * ─────────────────────────────────────────────────────────────────────
 */
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "miot_ble/miot_auth.h"
#include "miot_ble/miot_device.h"
#include "miot_ble/miot_beacon.h"

#include "gatt_miot.h"

void miot_port_esp32_crypto_init(void);

static const char *TAG = "MCO2";

/* ★★★ 改参数只动这一块 ★★★ */
#define MCO2_PID         0x6BDF          /* 秒秒测二氧化碳检测仪（轻享版） */
#define MCO2_NAME        "MHO-H413"      /* 扫描响应名字（认证型号） */

#define NVS_NS          "miaoco2"
#define NVS_KEY_ID      "ident"
#define NVS_KEY_FCNT    "fcnt"

/* ★派生 MAC：与树色 0x82:0x03 错开；0x82:0x07 → 空中 …:82:09 */
#define USE_CUSTOM_MAC  1
#if USE_CUSTOM_MAC
#define BASE_MAC_B4     0x82
#define BASE_MAC_B5     0x07
#endif

#define BOOT_PIN        9
#define ADV_PERIOD_MS   6000
#define EVENT_GAP_MS    400
#define EVENT_REPEAT    3
#define WAKE_WINDOW_MS  120000
#define ADV_CONN_ALWAYS 1
#define MCO2_SLOTS      4
/* ★GATT 保活：连上 App 后每 5s 推一次属性，避免 App 因静默判定「本地蓝牙未连接」
 * （实测：push 三拍后若不发流量，App 15s 后主动断连 reason=0x213，
 *  此时点设置开关只弹提示、根本不发 SET） */
#define HB_PERIOD_MS    5000

/* 对象号（可由串口 objbatt 热改，其它三个是公式定值） */
static uint16_t s_obj_temp = 0x4C01;
static uint16_t s_obj_hum  = 0x4C08;
static uint16_t s_obj_co2  = 0x4C1D;
static uint16_t s_obj_batt = 0x5003;
#define MB_OBJ_TEMP s_obj_temp
#define MB_OBJ_HUM  s_obj_hum
#define MB_OBJ_CO2  s_obj_co2
#define MB_OBJ_BATT s_obj_batt

static uint32_t s_fcnt;
static float    v_temp = 25.6f;
static float    v_hum  = 55.0f;
static uint16_t v_co2  = 620;            /* 3.1029 ppm 400~5000 */
static uint8_t  v_batt = 85;             /* 4.1003 uint8 0~100 */
static uint8_t  v_led  = 0;              /* 7.1 indicator-light power bool（标准模板映射，待实测确认） */
static uint8_t  v_buzz = 0;              /* 6.1 alarm bool（标准模板映射，待实测确认） */
static uint8_t  s_ev_obj;
static uint8_t  s_dirty_siid;
static uint16_t s_dirty_piid;
static int      s_ev_left;
static uint32_t s_wake_until;

static miot_auth_t   s_auth;
static miot_device_t s_dev;
static miot_port_t   s_port;

static uint8_t  s_mac_air[6];
static uint8_t  s_frame[32];
static int      s_idx;
static uint8_t  s_flen;
static int      s_logged_in;
static int      s_was_bound;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static bool win_active(void)
{
    return s_wake_until && (int32_t)(s_wake_until - now_ms()) > 0;
}

static uint32_t port_time_now(void *user)
{
    (void)user;
    return now_ms();
}

static int gap_event_cb(struct ble_gap_event *event, void *arg);

static void id_save(void *user, const miot_auth_identity_t *id)
{
    (void)user;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(h, NVS_KEY_ID, id, sizeof(*id));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "绑定身份已保存（did %02X %02X %02X %02X）",
             id->did[0], id->did[1], id->did[2], id->did[3]);
}

static bool id_load(void *user, miot_auth_identity_t *id)
{
    (void)user;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = sizeof(*id);
    esp_err_t err = nvs_get_blob(h, NVS_KEY_ID, id, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(*id)) return false;
    ESP_LOGI(TAG, "读到已保存的绑定身份（did %02X %02X %02X %02X）",
             id->did[0], id->did[1], id->did[2], id->did[3]);
    return true;
}

/* 网关按 32 位 frame_cnt 判重，重启后回退的帧会被当重放丢弃。
 * 上电跳 20000（约 33h 使用量）保证永远领先（树色 9706842 的教训）。 */
#define FCNT_BOOT_JUMP  20000u

static void fcnt_load(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, NVS_KEY_FCNT, &v) != ESP_OK) v = 1;
        nvs_close(h);
    }
    s_fcnt = v + FCNT_BOOT_JUMP;
    ESP_LOGI(TAG, "frame_cnt 载入 %u → 跳到 %u", v, s_fcnt);
}

static void fcnt_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, NVS_KEY_FCNT, s_fcnt);
    nvs_commit(h);
    nvs_close(h);
}

/* ---------------- 环境值持久化 ----------------
 * 板子没有真实传感器，值靠串口设定；串口关闭时 DTR/RTS 跳变会复位，
 * 值写 NVS 保证断电/复位后云端数据稳定。 */
#define NVS_KEY_VALS "vals"

typedef struct __attribute__((packed)) {
    float    temp;
    float    hum;
    uint16_t co2;
    uint8_t  batt;
    uint8_t  led;
    uint8_t  buzz;
    uint8_t  rsv;
} mco2_vals_t;

static void vals_load(void)
{
    nvs_handle_t h;
    mco2_vals_t v;
    size_t len = sizeof(v);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, NVS_KEY_VALS, &v, &len) == ESP_OK && len == sizeof(v)) {
        v_temp = v.temp; v_hum = v.hum; v_co2 = v.co2; v_batt = v.batt;
        v_led = v.led; v_buzz = v.buzz;
        ESP_LOGI(TAG, "已恢复环境值 T=%.1f H=%.1f CO2=%u BATT=%u LED=%u BUZZ=%u",
                 v_temp, v_hum, v_co2, v_batt, v_led, v_buzz);
    }
    nvs_close(h);
}

static void vals_save(void)
{
    nvs_handle_t h;
    mco2_vals_t v;
    memset(&v, 0, sizeof(v));
    v.temp = v_temp; v.hum = v_hum; v.co2 = v_co2; v.batt = v_batt;
    v.led = v_led; v.buzz = v_buzz;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_blob(h, NVS_KEY_VALS, &v, sizeof(v)) == ESP_OK) nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "环境值已存入 NVS");
}

static void port_log(void *user, int level, const char *tag, const char *fmt, ...)
{
    (void)user;
    va_list ap;
    va_start(ap, fmt);
    char buf[192];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (level == MIOT_LOG_ERROR)      ESP_LOGE(tag, "%s", buf);
    else if (level == MIOT_LOG_WARN)  ESP_LOGW(tag, "%s", buf);
    else                              ESP_LOGI(tag, "%s", buf);
}

static int port_random(void *user, uint8_t *out, size_t len)
{
    (void)user;
    esp_fill_random(out, len);
    return 0;
}

/* 保留空占位：LED/蜂鸣器实际走秒秒测私有服务 ebe0ccb0 */

/* GATT 属性表：对齐官方 _spec_miaomiaoce-co2.json 的 4 个标准属性。
 * 注意：v_co2 是 uint16_t，size 必须为 2（写 4 会越界读相邻变量）。
 * LED/报警/温标走秒秒测私有服务 ebe0ccb0（见 gatt_miot.c），不造假 6.1/7.1。 */
static miot_prop_t s_props[] = {
    { 3, 1001, MIOT_TYPE_FLOAT, MIOT_PROP_R, 4, &v_temp, 0, 0,        NULL, "temperature" },
    { 3, 1008, MIOT_TYPE_FLOAT, MIOT_PROP_R, 4, &v_hum,  0, 0,        NULL, "humidity" },
    { 3, 1029, MIOT_TYPE_U16,   MIOT_PROP_R, 2, &v_co2,  400, 5000,   NULL, "co2_density" },
    { 4, 1003, MIOT_TYPE_U8,    MIOT_PROP_R, 1, &v_batt, 0, 100,      NULL, "battery_level" },
};

static void push_all_props(void)
{
    gatt_miot_set_env(v_temp, (uint8_t)v_hum, v_co2, v_batt);
    if (!s_auth.logged_in || !gatt_miot_is_connected()) return;
    static miot_spec_value_t v[4];
    memset(v, 0, sizeof(v));
    v[0].siid=3; v[0].piid=1001; v[0].type=MIOT_TYPE_FLOAT; v[0].val.f=v_temp;
    v[1].siid=3; v[1].piid=1008; v[1].type=MIOT_TYPE_FLOAT; v[1].val.f=v_hum;
    v[2].siid=3; v[2].piid=1029; v[2].type=MIOT_TYPE_U16;   v[2].val.u16=v_co2;
    v[3].siid=4; v[3].piid=1003; v[3].type=MIOT_TYPE_U8;    v[3].val.u8=v_batt;
    miot_device_send_props_changed(&s_dev, v, 4);
    gatt_miot_notify_mmc_data();
    ESP_LOGI(TAG, "push_all_props T=%.1f H=%.1f CO2=%u BATT=%u",
             v_temp, v_hum, v_co2, v_batt);
}

static void push_one_prop(uint8_t siid, uint16_t piid)
{
    if (!s_auth.logged_in || !gatt_miot_is_connected()) return;
    static miot_spec_value_t v;
    memset(&v, 0, sizeof(v));
    v.siid=siid; v.piid=piid;
    if (siid==7 && piid==1) { v.type=MIOT_TYPE_BOOL; v.val.u8=v_led; }
    else if (siid==6 && piid==1) { v.type=MIOT_TYPE_BOOL; v.val.u8=v_buzz; }
    else if (piid==1001)      { v.type=MIOT_TYPE_FLOAT; v.val.f=v_temp; }
    else if (piid==1008)      { v.type=MIOT_TYPE_FLOAT; v.val.f=v_hum; }
    else if (piid==1029)      { v.type=MIOT_TYPE_U16;   v.val.u16=v_co2; }
    else                      { v.type=MIOT_TYPE_U8;    v.val.u8=v_batt; }
    miot_device_send_props_changed(&s_dev, &v, 1);
    ESP_LOGI(TAG, "properties_changed %u.%u", siid, piid);
}

static const char *slot_name(uint8_t s)
{
    switch (s) {
    case 0: return "温度";
    case 1: return "湿度";
    case 2: return "CO2";
    case 3: return "电量";
    default: return "未知";
    }
}

static size_t encode_slot(uint8_t *objs, uint8_t slot)
{
    switch (slot) {
    case 0:  return miot_beacon_obj_f32(objs, MB_OBJ_TEMP, v_temp);
    case 1:  return miot_beacon_obj_f32(objs, MB_OBJ_HUM,  v_hum);
    case 2:  return miot_beacon_obj_u16(objs, MB_OBJ_CO2,  v_co2);
    case 3:  return miot_beacon_obj_u8(objs,  MB_OBJ_BATT, v_batt);
    default: return miot_beacon_obj_u16(objs, MB_OBJ_CO2,  v_co2);
    }
}

static int build_frame(int idx)
{
    miot_beacon_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pid = MCO2_PID;
    memcpy(cfg.mac_air, s_mac_air, 6);

    if (!s_auth.bound) {
        int fl = miot_beacon_frame_hello(&cfg, s_fcnt, 2, s_frame, sizeof(s_frame));
        if (fl < 0) { ESP_LOGE(TAG, "hello 帧失败 rc=%d", fl); return fl; }
        s_frame[1] = 0x2A;
        s_flen = (uint8_t)fl;
        return fl;
    }

    memcpy(cfg.beacon_key, s_auth.id.bind_key, 16);

    uint8_t objs[16];
    uint8_t slot = (s_ev_left > 0) ? s_ev_obj : (uint8_t)(idx % MCO2_SLOTS);
    size_t n = encode_slot(objs, slot);

    int fl = miot_beacon_frame_v5_nomac(&cfg, s_fcnt, objs, n, s_frame, sizeof(s_frame));
    if (fl < 0) {
        ESP_LOGE(TAG, "加密帧失败 rc=%d", fl);
        return fl;
    }
    ESP_LOGI(TAG, "广播帧 槽=%u(%s) 帧长=%dB", slot, slot_name(slot), fl);
    if (win_active()) s_frame[1] = 0x5B;
    s_flen = (uint8_t)fl;
    return fl;
}

static void adv_start(void)
{
    if (ble_gap_adv_active()) return;

    static const ble_uuid16_t uuid_fe95 = BLE_UUID16_INIT(0xFE95);

    uint8_t sd[32];
    int n = 0;
    sd[n++] = 0x95; sd[n++] = 0xFE;
    memcpy(sd + n, s_frame, s_flen);
    n += s_flen;

    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof(f));
    f.uuids16 = &uuid_fe95;
    f.num_uuids16 = 1;
    f.uuids16_is_complete = 1;
    f.svc_data_uuid16 = sd;
    f.svc_data_uuid16_len = (uint8_t)n;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) {
        ESP_LOGE(TAG, "广播字段设置失败 rc=%d（帧 %dB）", rc, n);
        return;
    }

    static uint8_t mfr[16];
    int m = 0;
    mfr[m++] = 0x8F; mfr[m++] = 0x03;
    mfr[m++] = 0x30;
    mfr[m++] = (uint8_t)(s_auth.bound ? 0x00 : 0x20);
    mfr[m++] = (uint8_t)(MCO2_PID & 0xFF);
    mfr[m++] = (uint8_t)(MCO2_PID >> 8);
    mfr[m++] = (uint8_t)s_fcnt;
    for (int i = 0; i < 6; i++) mfr[m++] = s_mac_air[i];
    mfr[m++] = 0x08;

    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.name = (const uint8_t *)MCO2_NAME;
    rsp.name_len = sizeof(MCO2_NAME) - 1;
    rsp.name_is_complete = 1;
    rsp.mfg_data = mfr;
    rsp.mfg_data_len = (uint8_t)m;
    if (ble_gap_adv_rsp_set_fields(&rsp) != 0) ESP_LOGW(TAG, "扫描响应设置失败");

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
#if ADV_CONN_ALWAYS
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
#else
    p.conn_mode = win_active() ? BLE_GAP_CONN_MODE_UND : BLE_GAP_CONN_MODE_NON;
#endif
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    if (win_active()) {
        p.itvl_min = 48;
        p.itvl_max = 80;
    } else {
        p.itvl_min = s_auth.bound ? 800 : 160;
        p.itvl_max = s_auth.bound ? 800 : 320;
    }

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &p,
                           gap_event_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "广播启动失败 rc=%d", rc);
}

static void adv_refresh(void)
{
    if (gatt_miot_is_connected()) return;
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    adv_start();
}

static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            gatt_miot_on_connect(event->connect.conn_handle, BLE_ATT_MTU_DFLT);
            ble_gap_adv_stop();
            ESP_LOGI(TAG, "手机连上来了（广播已暂停）");
        } else {
            ESP_LOGW(TAG, "连接失败 status=%d", event->connect.status);
            adv_start();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        gatt_miot_on_disconnect();
        miot_auth_on_disconnect(&s_auth);
        miot_device_session_reset(&s_dev);
        s_logged_in = 0;
        if (s_dirty_piid) {
            uint8_t siid = s_dirty_siid;
            uint16_t pid = s_dirty_piid;
            s_dirty_siid = 0; s_dirty_piid = 0;
            push_one_prop(siid, pid);
        }

        if (s_auth.bound != s_was_bound) {
            s_was_bound = s_auth.bound;
            build_frame(s_idx);
        }
        adv_start();
        ESP_LOGI(TAG, "手机断开（reason=0x%02x），恢复广播", event->disconnect.reason);
        return 0;

    case BLE_GAP_EVENT_MTU:
        gatt_miot_on_mtu(event->mtu.value);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        adv_start();
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "App 订阅 attr=%u notify=%d",
                 event->subscribe.attr_handle, event->subscribe.cur_notify);
        /* 转发给 GATT 层：12 特征版的 pick_chan 靠订阅状态把 spec 应答投到
         * App 实际写入的通道（001A），不转发则路由失效、App 收不到 SET 回执 */
        gatt_miot_on_subscribe(event->subscribe.attr_handle, event->subscribe.cur_notify);
        return 0;

    default:
        return 0;
    }
}

static void on_sync(void)
{
    uint8_t addr[6];
    if (ble_hs_util_ensure_addr(0) == 0 &&
        ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, addr, NULL) == 0) {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_BT);
        for (int i = 0; i < 6; i++) s_mac_air[i] = mac[5 - i];
    }
    ESP_LOGI(TAG, "协议栈就绪  MAC %02X:%02X:%02X:%02X:%02X:%02X  %s",
             s_mac_air[5], s_mac_air[4], s_mac_air[3],
             s_mac_air[2], s_mac_air[1], s_mac_air[0],
             s_auth.bound ? "已绑定" : "未绑定（等待米家添加）");

    s_idx = 0;
    build_frame(s_idx);
    adv_start();
    s_was_bound = s_auth.bound;
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void fire_slot(uint8_t slot, const char *src)
{
    s_fcnt++;
    fcnt_save();   /* 事件触发低频，顺手落盘 */
    s_ev_obj = slot;
    s_ev_left = EVENT_REPEAT;
    s_wake_until = now_ms() + WAKE_WINDOW_MS;
    /* GATT 双通路：连着 App 时立刻 properties_changed */
    if (slot == 3) {
        s_dirty_siid = 4; s_dirty_piid = 1003;
        push_one_prop(4, 1003);
    } else {
        static const uint16_t pids[3] = {1001, 1008, 1029};
        s_dirty_siid = 3;
        s_dirty_piid = pids[slot % 3];
        push_one_prop(3, s_dirty_piid);
    }
    build_frame(s_idx);
    adv_refresh();
}

static void btn_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (gpio_get_level(BOOT_PIN) == 0) {
            int ms = 0;
            while (gpio_get_level(BOOT_PIN) == 0) {
                vTaskDelay(pdMS_TO_TICKS(50));
                ms += 50;
                if (ms >= 5000) {
                    ESP_LOGW(TAG, "长按 5 秒 → 恢复出厂");
                    nvs_flash_erase();
                    vTaskDelay(pdMS_TO_TICKS(200));
                    esp_restart();
                }
            }
            if (ms >= 60) {
                static uint8_t rot;
                fire_slot(rot, "按键");
                rot = (uint8_t)((rot + 1) % MCO2_SLOTS);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

/* 串口：temp hum co2 batt led buzz fire info objbatt factory */
static void cli_task(void *arg)
{
    (void)arg;
    char line[64];
    for (;;) {
        if (fgets(line, sizeof(line), stdin) == NULL) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        for (char *p = line; *p; p++) { if (*p == '\r' || *p == '\n') { *p = 0; break; } }

        if (!strncmp(line, "temp", 4)) {
            const char *a = line + 4; while (*a == ' ') a++;
            if (*a) { v_temp = (float)atof(a);
                      ESP_LOGW(TAG, ">>> 温度 = %.1f", v_temp);
                      vals_save(); fire_slot(0, "串口"); }
        } else if (!strncmp(line, "hum", 3)) {
            const char *a = line + 3; while (*a == ' ') a++;
            if (*a) { v_hum = (float)atof(a);
                      ESP_LOGW(TAG, ">>> 湿度 = %.1f", v_hum);
                      vals_save(); fire_slot(1, "串口"); }
        } else if (!strncmp(line, "co2", 3)) {
            const char *a = line + 3; while (*a == ' ') a++;
            if (*a) { uint16_t x = (uint16_t)atoi(a);
                      if (x < 400) x = 400;
                      if (x > 5000) x = 5000;
                      v_co2 = x;
                      ESP_LOGW(TAG, ">>> CO2 = %u ppm", v_co2);
                      vals_save(); fire_slot(2, "串口"); }
        } else if (!strncmp(line, "batt", 4)) {
            const char *a = line + 4; while (*a == ' ') a++;
            if (*a) { v_batt = (uint8_t)atoi(a);
                      ESP_LOGW(TAG, ">>> 电量 = %u", v_batt);
                      vals_save(); fire_slot(3, "串口"); }
        } else if (!strncmp(line, "fire", 4)) {
            const char *a = line + 4; while (*a == ' ') a++;
            if (*a) fire_slot((uint8_t)atoi(a), "串口");
        } else if (!strncmp(line, "led", 3)) {
            const char *a = line + 3; while (*a == ' ') a++;
            if (*a) { v_led = (uint8_t)atoi(a) ? 1 : 0;
                      ESP_LOGW(TAG, ">>> LED指示灯 = %u", v_led);
                      vals_save(); push_one_prop(7, 1); }
        } else if (!strncmp(line, "buzz", 4)) {
            const char *a = line + 4; while (*a == ' ') a++;
            if (*a) { v_buzz = (uint8_t)atoi(a) ? 1 : 0;
                      ESP_LOGW(TAG, ">>> 蜂鸣器报警 = %u", v_buzz);
                      vals_save(); push_one_prop(6, 1); }
        } else if (!strncmp(line, "info", 4)) {
            ESP_LOGI(TAG, "PID=0x%04X MAC %02X:%02X:%02X:%02X:%02X:%02X bound=%d "
                     "T=%.1f H=%.1f CO2=%u BATT=%u LED=%u BUZZ=%u OBJ=0x%04X",
                     MCO2_PID,
                     s_mac_air[5], s_mac_air[4], s_mac_air[3],
                     s_mac_air[2], s_mac_air[1], s_mac_air[0],
                     s_auth.bound, v_temp, v_hum, v_co2, v_batt,
                     v_led, v_buzz, s_obj_batt);
        } else if (!strncmp(line, "objbatt", 7)) {
            const char *a = line + 7; while (*a == ' ') a++;
            if (*a) { s_obj_batt = (uint16_t)strtoul(a, NULL, 16);
                      ESP_LOGW(TAG, "batt 对象 -> 0x%04X", s_obj_batt); }
            else ESP_LOGI(TAG, "batt 对象 0x%04X", s_obj_batt);
        } else if (!strncmp(line, "factory", 7)) {
            ESP_LOGW(TAG, "串口 factory → 擦身份重启");
            nvs_flash_erase(); vTaskDelay(pdMS_TO_TICKS(200)); esp_restart();
        }
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

#if USE_CUSTOM_MAC
    {
        uint8_t base[6] = { 0x10, 0x00, 0x3B, 0xCE, BASE_MAC_B4, BASE_MAC_B5 };
        esp_base_mac_addr_set(base);
    }
#endif

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOOT_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    xTaskCreate(btn_task, "btn", 3072, NULL, 3, NULL);
    xTaskCreate(cli_task, "cli", 3072, NULL, 3, NULL);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    for (int i = 0; i < 6; i++) s_mac_air[i] = mac[5 - i];

    miot_port_esp32_crypto_init();
    fcnt_load();
    vals_load();   /* 恢复上次设定的环境值，避免复位后回默认 */

    ESP_LOGI(TAG, "===== 二氧化碳检测仪·轻享版 小白版（MHO-H413 / 0x%04X）=====", MCO2_PID);
    ESP_LOGI(TAG, "用法：米家 App → + → 添加设备 → 点 MHO-H413/二氧化碳检测仪 → 绑定");
    ESP_LOGI(TAG, "      串口 temp/hum/co2/batt/led/buzz + fire   短按轮换   长按 5s 恢复出厂");

    memset(&s_port, 0, sizeof(s_port));
    s_port.send_notify = gatt_miot_notify_spec;
    s_port.time_now    = port_time_now;
    s_port.random      = port_random;
    s_port.log         = port_log;

    miot_device_init(&s_dev, &s_port);
    miot_device_attach(&s_dev, s_props, sizeof(s_props)/sizeof(s_props[0]),
                       NULL, NULL, NULL);

    miot_auth_port_t ap;
    memset(&ap, 0, sizeof(ap));
    ap.notify_0010 = gatt_miot_notify_auth_0010;
    ap.notify_0019 = gatt_miot_notify_auth_0019;
    ap.save        = id_save;
    ap.load        = id_load;
    ap.random      = port_random;
    miot_auth_init(&s_auth, &ap);

    uint32_t t0 = now_ms();
    miot_auth_prepare(&s_auth);
    ESP_LOGI(TAG, "ECDH 预生成 %lums", (unsigned long)(now_ms() - t0));

    if (nimble_port_init() != ESP_OK) {
        ESP_LOGE(TAG, "蓝牙协议栈初始化失败");
        return;
    }
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = NULL;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(MCO2_NAME);
    gatt_miot_register_svcs();
    gatt_miot_bind(&s_auth, &s_dev);
    gatt_miot_set_pid(MCO2_PID);   /* App 读 0002 做设备确认，须在 register 后设置 */
    gatt_miot_set_env(v_temp, (uint8_t)v_hum, v_co2, v_batt);
    ble_att_set_preferred_mtu(247);

    nimble_port_freertos_init(host_task);

    uint32_t last_adv = 0;
    uint32_t hb_at = 0;

    for (;;) {
        uint32_t t = now_ms();
        miot_auth_poll(&s_auth, t);

        if (s_auth.logged_in && !s_logged_in) {
            s_logged_in = 1;
            miot_device_set_session_keys(&s_dev, miot_auth_session_keys(&s_auth));
            ESP_LOGI(TAG, "*** 会话建立（spec 通道就绪）***");
            push_all_props();
            /* App 往往在 session 后 ~300ms 才 SUBSCRIBE，连推三拍防错过初值窗口 */
            vTaskDelay(pdMS_TO_TICKS(300));
            push_all_props();
            vTaskDelay(pdMS_TO_TICKS(700));
            push_all_props();
            ESP_LOGI(TAG, "delayed push_all x3 done");
            hb_at = now_ms() + HB_PERIOD_MS;
        }

        /* GATT 保活 notify：会话期间每 5s 同步私有服务并推一次 CO2 */
        if (s_auth.logged_in && gatt_miot_is_connected() && (int32_t)(t - hb_at) >= 0) {
            hb_at = t + HB_PERIOD_MS;
            gatt_miot_set_env(v_temp, (uint8_t)v_hum, v_co2, v_batt);
            gatt_miot_notify_mmc_data();
            push_one_prop(3, 1029);
        }

        if (s_auth.bound != s_was_bound) {
            s_was_bound = s_auth.bound;
            ESP_LOGI(TAG, "*** %s ***", s_was_bound ? "绑定成功，广播切到已绑定形态"
                                                     : "绑定状态被清除");
            build_frame(s_idx);
            adv_refresh();
        }

        {
            static bool win_was;
            bool win_now = win_active();
            if (win_was && !win_now) {
                build_frame(s_idx);
                adv_refresh();
            }
            win_was = win_now;
        }

        if (!gatt_miot_is_connected()) {
            uint32_t period = s_ev_left > 0 ? EVENT_GAP_MS : ADV_PERIOD_MS;
            if (t - last_adv >= period) {
                last_adv = t;
                if (s_ev_left > 0) {
                    s_ev_left--;
                    s_fcnt++;
                    ESP_LOGI(TAG, "事件帧 %s（剩 %d 次）",
                             slot_name(s_ev_obj), s_ev_left);
                } else {
                    s_idx = (s_idx + 1) % MCO2_SLOTS;
                    s_fcnt++;
                    if ((s_fcnt % 10) == 0) fcnt_save();
                }
                if (build_frame(s_idx) >= 0) adv_refresh();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

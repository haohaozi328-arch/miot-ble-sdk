/**
 * @file app_main.c
 * @brief 领普温湿度计 KS2（linp.sensor_ht.ks2bb / KS2BB / PID 0x520B）
 *
 * ─────────────────────────────────────────────────────────────────────
 * ① 被米家 App 发现并绑定（0xFE95 + 标准认证，见 gatt_miot.c）
 * ② 温/湿/电量三槽加密 MiBeacon 广播轮播上云，并同步提供 GATT spec 直连
 * ③ BOOT 键 / 串口支持单击、双击、长按事件帧快广播抢占上报
 * ④ fcnt 启动跳 20000 + 事件落盘 + 温湿度/电量 NVS 持久化（防重启回退丢帧）
 *
 * 长按 BOOT 5 秒或串口 factory = 恢复出厂。
 *
 * ★MIoT Spec（urn:miot-spec-v2:device:temperature-humidity-sensor:0000A00A:linp-ks2bb:1）
 *   属性对象号公式：eid = 0x4000 | (siid<<10) | (piid-1000)
 *     温度  2.p.1001  float32  → 0x4801 (18433)
 *     湿度  2.p.1002  uint8    → 0x4802 (18434)
 *     电量  4.p.1003  uint8    → 0x5003 (20483)
 *   事件对象号公式：eid = 0x4200 | (siid<<10) | (eiid-1000)
 *     单击  5.e.1012           → 0x560C (22028)
 *     双击  5.e.1013           → 0x560D (22029)
 *     长按  5.e.1014           → 0x560E (22030)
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
#include "miot_ble/miot_props.h"
#include "miot_ble/miot_spec.h"

#include "gatt_miot.h"

void miot_port_esp32_crypto_init(void);

static const char *TAG = "KS2BB";

/* ★★★ 改参数只动这一块 ★★★ */
#define KS2_PID          0x520B          /* 领普温湿度计 KS2 (linp.sensor_ht.ks2bb, pdid 21003) */
#define KS2_NAME         "KS2BB"         /* 扫描响应设备名 */

#define NVS_NS           "ks2bb"
#define NVS_KEY_ID       "ident"
#define NVS_KEY_FCNT     "fcnt"
#define NVS_KEY_VALS     "vals"

/* ★派生 MAC：独立后缀（occ_es3=0x76:0x01，本工程用 0x77:0x01 → 空中 BT MAC 末字节 0x02） */
#define USE_CUSTOM_MAC   1
#if USE_CUSTOM_MAC
#define BASE_MAC_B4      0x77
#define BASE_MAC_B5      0x01
#endif

#define BOOT_PIN         9
#define ADV_PERIOD_MS    4000            /* 常态三槽轮播间隔（一圈 12s） */
#define REPEAT_MS        2500            /* 按键事件快广播持续时长 */
#define WAKE_WINDOW_MS   120000
#define ADV_CONN_ALWAYS  1
#define KS2_SLOTS        3               /* 0=温度 1=湿度 2=电量 */

/* 启动跳过一段 fcnt：避免复位回退被网关按 32 位计数器判重丢帧 */
#define FCNT_BOOT_JUMP   20000u

/* ── 对象号（支持串口运行时微调）── */
static uint16_t s_obj_temp   = 0x4801;   /* 2.p.1001 float32 ℃ */
static uint16_t s_obj_hum    = 0x4802;   /* 2.p.1002 uint8 %   */
static uint16_t s_obj_batt   = 0x5003;   /* 4.p.1003 uint8 %   */
static uint16_t s_obj_click  = 0x560C;   /* 5.e.1012 单击      */
static uint16_t s_obj_double = 0x560D;   /* 5.e.1013 双击      */
static uint16_t s_obj_hold   = 0x560E;   /* 5.e.1014 长按      */

static uint32_t s_fcnt;
static float    v_temp = 25.6f;          /* ℃ */
static uint8_t  v_hum  = 56;             /* % */
static uint8_t  v_batt = 88;             /* % */

static uint16_t s_btn_obj;
static uint32_t s_btn_until;
static const char *s_btn_name = "IDLE";

static uint32_t s_wake_until;
static int      s_slot;
static int      s_force_slot = -1;       /* 串口改值后立刻优先播该槽 */

static miot_auth_t   s_auth;
static miot_device_t s_dev;
static miot_port_t   s_port;

static uint8_t  s_mac_air[6];
static uint8_t  s_frame[32];
static uint8_t  s_flen;
static int      s_logged_in;
static int      s_was_bound;
static bool     s_win_prev;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static bool win_active(void) { return s_wake_until && (int32_t)(s_wake_until - now_ms()) > 0; }
static uint32_t port_time_now(void *user) { (void)user; return now_ms(); }
static int gap_event_cb(struct ble_gap_event *event, void *arg);

/* ---------------- 身份与状态持久化 ---------------- */
static void id_save(void *user, const miot_auth_identity_t *id)
{
    (void)user;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(h, NVS_KEY_ID, id, sizeof(*id));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "绑定身份已保存（did %02X %02X %02X %02X）%s",
             id->did[0], id->did[1], id->did[2], id->did[3],
             err == ESP_OK ? "" : " 写入失败");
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
    ESP_LOGI(TAG, "读到已绑定身份（did %02X %02X %02X %02X）",
             id->did[0], id->did[1], id->did[2], id->did[3]);
    return true;
}

static void fcnt_load(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, NVS_KEY_FCNT, &v) != ESP_OK) v = 1;
        nvs_close(h);
    }
    s_fcnt = v + FCNT_BOOT_JUMP;
    ESP_LOGI(TAG, "frame_cnt 载入 %lu → 跳到 %lu", (unsigned long)v, (unsigned long)s_fcnt);
}

static void fcnt_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, NVS_KEY_FCNT, s_fcnt);
    nvs_commit(h);
    nvs_close(h);
}

typedef struct __attribute__((packed)) {
    float   temp;
    uint8_t hum;
    uint8_t batt;
    uint8_t rsv[2];
} ks2_vals_t;

static void vals_load(void)
{
    nvs_handle_t h;
    ks2_vals_t v;
    size_t len = sizeof(v);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, NVS_KEY_VALS, &v, &len) == ESP_OK && len == sizeof(v)) {
        v_temp = v.temp;
        v_hum  = v.hum;
        if (v.batt) v_batt = v.batt;
        ESP_LOGI(TAG, "已恢复环境值 T=%.1f H=%u%% BATT=%u%%", v_temp, v_hum, v_batt);
    }
    nvs_close(h);
}

static void vals_save(void)
{
    nvs_handle_t h;
    ks2_vals_t v;
    memset(&v, 0, sizeof(v));
    v.temp = v_temp;
    v.hum  = v_hum;
    v.batt = v_batt;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_blob(h, NVS_KEY_VALS, &v, sizeof(v)) == ESP_OK) nvs_commit(h);
    nvs_close(h);
}

/* ---------------- 日志与随机数 ---------------- */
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

/* ---------------- GATT Spec 属性表 ---------------- */
static miot_prop_t s_props[] = {
    { 2, 1001, MIOT_TYPE_FLOAT, MIOT_PROP_R, 4, &v_temp, 0, 0,   NULL, "temperature" },
    { 2, 1002, MIOT_TYPE_U8,    MIOT_PROP_R, 1, &v_hum,  0, 100, NULL, "humidity" },
    { 4, 1003, MIOT_TYPE_U8,    MIOT_PROP_R, 1, &v_batt, 0, 100, NULL, "battery" },
};

static bool dev_on_get(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out)
{
    (void)user;
    memset(out, 0, sizeof(*out));
    out->siid = siid;
    out->piid = piid;
    out->result = 0;
    if (siid == 2 && piid == 1001) {
        out->type = MIOT_TYPE_FLOAT;
        out->val.f = v_temp;
    } else if (siid == 2 && piid == 1002) {
        out->type = MIOT_TYPE_U8;
        out->val.u8 = v_hum;
    } else if (siid == 4 && piid == 1003) {
        out->type = MIOT_TYPE_U8;
        out->val.u8 = v_batt;
    } else {
        /* 未知私有属性回 u8=0，避免初始化中断 */
        out->type = MIOT_TYPE_U8;
        out->val.u8 = 0;
    }
    return true;
}

static bool dev_on_set(void *user, uint8_t siid, uint16_t piid, const miot_spec_value_t *in)
{
    (void)user;
    ESP_LOGI(TAG, "<<< App 下发 set %u.%u type=%u", siid, piid, in->type);
    return false;
}

static void push_all_props(void)
{
    if (!s_auth.logged_in || !gatt_miot_is_connected()) return;
    miot_spec_value_t v[3];
    memset(v, 0, sizeof(v));
    v[0].siid = 2; v[0].piid = 1001; v[0].type = MIOT_TYPE_FLOAT; v[0].val.f  = v_temp;
    v[1].siid = 2; v[1].piid = 1002; v[1].type = MIOT_TYPE_U8;    v[1].val.u8 = v_hum;
    v[2].siid = 4; v[2].piid = 1003; v[2].type = MIOT_TYPE_U8;    v[2].val.u8 = v_batt;
    miot_device_send_props_changed(&s_dev, v, 3);
    ESP_LOGI(TAG, "push_all_props T=%.1f H=%u%% BATT=%u%%", v_temp, v_hum, v_batt);
}

/* ---------------- MiBeacon 广播帧 ---------------- */
static int build_frame(void)
{
    miot_beacon_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pid = KS2_PID;
    memcpy(cfg.mac_air, s_mac_air, 6);

    if (!s_auth.bound) {
        int fl = miot_beacon_frame_hello(&cfg, s_fcnt, 2 /* 后绑定 */, s_frame, sizeof(s_frame));
        if (fl < 0) { ESP_LOGE(TAG, "hello 帧失败 rc=%d", fl); return fl; }
        s_frame[1] = 0x2A;
        s_flen = (uint8_t)fl;
        return fl;
    }

    memcpy(cfg.beacon_key, s_auth.id.bind_key, 16);

    uint8_t objs[16];
    size_t n = 0;

    if (s_btn_obj) {
        /* 按键事件帧（无参事件也兼容 1B=1 载荷，与 MiBeacon2 按键规范一致） */
        n = miot_beacon_obj_u8(objs, s_btn_obj, 1);
        ESP_LOGI(TAG, "事件帧 对象=0x%04X (%s) fcnt=%lu",
                 s_btn_obj, s_btn_name, (unsigned long)s_fcnt);
    } else {
        int slot = (s_force_slot >= 0) ? s_force_slot : s_slot;
        s_force_slot = -1;
        switch (slot) {
        case 0:
            n = miot_beacon_obj_f32(objs, s_obj_temp, v_temp);
            ESP_LOGI(TAG, "轮播 槽0(温度) 0x%04X=%.1f℃ fcnt=%lu",
                     s_obj_temp, v_temp, (unsigned long)s_fcnt);
            break;
        case 1:
            n = miot_beacon_obj_u8(objs, s_obj_hum, v_hum);
            ESP_LOGI(TAG, "轮播 槽1(湿度) 0x%04X=%u%% fcnt=%lu",
                     s_obj_hum, v_hum, (unsigned long)s_fcnt);
            break;
        default:
            n = miot_beacon_obj_u8(objs, s_obj_batt, v_batt);
            ESP_LOGI(TAG, "轮播 槽2(电量) 0x%04X=%u%% fcnt=%lu",
                     s_obj_batt, v_batt, (unsigned long)s_fcnt);
            break;
        }
    }

    int fl = miot_beacon_frame_v5_nomac(&cfg, s_fcnt, objs, n, s_frame, sizeof(s_frame));
    if (fl < 0) { ESP_LOGE(TAG, "加密帧失败 rc=%d", fl); return fl; }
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
    if (rc != 0) { ESP_LOGE(TAG, "广播字段设置失败 rc=%d", rc); return; }

    static uint8_t mfr[16];
    int m = 0;
    mfr[m++] = 0x8F; mfr[m++] = 0x03;
    mfr[m++] = 0x30;
    mfr[m++] = (uint8_t)(s_auth.bound ? 0x00 : 0x20);
    mfr[m++] = (uint8_t)(KS2_PID & 0xFF);
    mfr[m++] = (uint8_t)(KS2_PID >> 8);
    mfr[m++] = (uint8_t)s_fcnt;
    for (int i = 0; i < 6; i++) mfr[m++] = s_mac_air[i];
    mfr[m++] = 0x08;

    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.name = (const uint8_t *)KS2_NAME;
    rsp.name_len = sizeof(KS2_NAME) - 1;
    rsp.name_is_complete = 1;
    rsp.mfg_data = mfr;
    rsp.mfg_data_len = (uint8_t)m;
    if (ble_gap_adv_rsp_set_fields(&rsp) != 0) ESP_LOGW(TAG, "扫描响应设置失败");

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
#if ADV_CONN_ALWAYS
    p.conn_mode = gatt_miot_is_connected() ? BLE_GAP_CONN_MODE_NON : BLE_GAP_CONN_MODE_UND;
#else
    p.conn_mode = (!gatt_miot_is_connected() && win_active())
                      ? BLE_GAP_CONN_MODE_UND : BLE_GAP_CONN_MODE_NON;
#endif
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    if (s_btn_obj || win_active()) {
        p.itvl_min = 48;
        p.itvl_max = 80;
    } else {
        p.itvl_min = s_auth.bound ? 800 : 160;
        p.itvl_max = s_auth.bound ? 800 : 320;
    }

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &p, gap_event_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "广播启动失败 rc=%d", rc);
}

static void adv_refresh(void)
{
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    adv_start();
}

static void fire_event(uint16_t obj, const char *name)
{
    s_btn_obj    = obj;
    s_btn_name   = name;
    s_btn_until  = now_ms() + REPEAT_MS;
    s_wake_until = now_ms() + WAKE_WINDOW_MS;
    s_fcnt++;
    fcnt_save();
    if (build_frame() >= 0) adv_refresh();
    ESP_LOGW(TAG, ">>> 按键事件 0x%04X (%s)  快广播 %dms", obj, name, REPEAT_MS);
}

static void fire_slot(int slot)
{
    s_btn_obj    = 0;
    s_force_slot = slot;
    s_fcnt++;
    fcnt_save();
    if (build_frame() >= 0) adv_refresh();
    push_all_props();
}

/* ---------------- GAP 事件 ---------------- */
static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            gatt_miot_on_connect(event->connect.conn_handle, BLE_ATT_MTU_DFLT);
            adv_refresh();  /* 切非连接广播，兼容确认配对 */
            ESP_LOGI(TAG, "手机连上来了");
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
        if (s_auth.bound != s_was_bound) { s_was_bound = s_auth.bound; build_frame(); }
        adv_refresh();
        ESP_LOGI(TAG, "手机断开（reason=0x%02x），恢复可连接广播", event->disconnect.reason);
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
        gatt_miot_on_subscribe(event->subscribe.attr_handle, event->subscribe.cur_notify);
        return 0;
    default:
        return 0;
    }
}

/* ---------------- 启动回调 ---------------- */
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
             s_mac_air[5], s_mac_air[4], s_mac_air[3], s_mac_air[2], s_mac_air[1], s_mac_air[0],
             s_auth.bound ? "已绑定" : "未绑定（等待米家添加）");
    build_frame();
    adv_start();
    gatt_miot_dump_handles();
    s_was_bound = s_auth.bound;
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---------------- BOOT 键（GPIO9）----------------
 * 单击(<1s 无连击) → 0x560C
 * 双击(400ms 内二次按) → 0x560D
 * 长按(≥1s) → 0x560E
 * 超长按(≥5s) → 恢复出厂
 */
static void btn_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (gpio_get_level(BOOT_PIN) == 0) {
            int ms = 0;
            while (gpio_get_level(BOOT_PIN) == 0) {
                vTaskDelay(pdMS_TO_TICKS(100));
                ms += 100;
                if (ms >= 5000) {
                    ESP_LOGW(TAG, "BOOT 按住 5s → 擦身份重启");
                    nvs_flash_erase();
                    vTaskDelay(pdMS_TO_TICKS(200));
                    esp_restart();
                }
            }
            if (ms < 60) { vTaskDelay(pdMS_TO_TICKS(30)); continue; }

            if (ms >= 1000) {
                fire_event(s_obj_hold, "HOLD");
            } else {
                bool dbl = false;
                for (int t0 = 0; t0 < 400; t0 += 20) {
                    vTaskDelay(pdMS_TO_TICKS(20));
                    if (gpio_get_level(BOOT_PIN) == 0) { dbl = true; break; }
                }
                if (dbl) {
                    while (gpio_get_level(BOOT_PIN) == 0) vTaskDelay(pdMS_TO_TICKS(30));
                    fire_event(s_obj_double, "DOUBLE");
                } else {
                    fire_event(s_obj_click, "CLICK");
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

/* ---------------- 串口 CLI ----------------
 * temp <f>         改温度（℃）并存 NVS + 立即播
 * hum  <0..100>    改湿度（%）并存 NVS + 立即播
 * batt <0..100>    改电量（%）并存 NVS + 立即播
 * click/double/hold 触发按键事件快广播
 * objbatt <hex>    切换电量对象号（默认 0x5003，可试 0x100A）
 * info             打印当前状态
 * factory          擦 NVS 重启
 */
static uint16_t hex16(const char *s)
{
    return (uint16_t)strtoul(s, NULL, 16);
}

static void cli_task(void *arg)
{
    (void)arg;
    char line[80];
    for (;;) {
        if (fgets(line, sizeof(line), stdin) == NULL) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        for (char *p = line; *p; p++) { if (*p == '\r' || *p == '\n') { *p = 0; break; } }

        if (!strncmp(line, "temp", 4)) {
            const char *a = line + 4; while (*a == ' ') a++;
            if (*a) {
                v_temp = strtof(a, NULL);
                vals_save();
                ESP_LOGW(TAG, "温度改为 %.1f℃", v_temp);
                fire_slot(0);
            }
        } else if (!strncmp(line, "hum", 3)) {
            const char *a = line + 3; while (*a == ' ') a++;
            if (*a) {
                int n = atoi(a);
                v_hum = (uint8_t)(n < 0 ? 0 : (n > 100 ? 100 : n));
                vals_save();
                ESP_LOGW(TAG, "湿度改为 %u%%", v_hum);
                fire_slot(1);
            }
        } else if (!strncmp(line, "batt", 4)) {
            const char *a = line + 4; while (*a == ' ') a++;
            if (*a) {
                int n = atoi(a);
                v_batt = (uint8_t)(n < 0 ? 0 : (n > 100 ? 100 : n));
                vals_save();
                ESP_LOGW(TAG, "电量改为 %u%%", v_batt);
                fire_slot(2);
            }
        } else if (!strncmp(line, "click", 5)) {
            fire_event(s_obj_click, "CLICK");
        } else if (!strncmp(line, "double", 6)) {
            fire_event(s_obj_double, "DOUBLE");
        } else if (!strncmp(line, "hold", 4)) {
            fire_event(s_obj_hold, "HOLD");
        } else if (!strncmp(line, "objbatt", 7)) {
            const char *a = line + 7; while (*a == ' ') a++;
            if (*a) {
                s_obj_batt = hex16(a);
                ESP_LOGW(TAG, "电量对象号改为 0x%04X", s_obj_batt);
                fire_slot(2);
            }
        } else if (!strncmp(line, "info", 4)) {
            ESP_LOGI(TAG, "PID=0x%04X name=%s bound=%d logged_in=%d T=%.1f H=%u%% BATT=%u%% "
                          "obj(T=0x%04X H=0x%04X B=0x%04X C=0x%04X D=0x%04X Hold=0x%04X) fcnt=%lu",
                     KS2_PID, KS2_NAME, s_auth.bound, s_logged_in, v_temp, v_hum, v_batt,
                     s_obj_temp, s_obj_hum, s_obj_batt, s_obj_click, s_obj_double, s_obj_hold,
                     (unsigned long)s_fcnt);
        } else if (!strncmp(line, "factory", 7)) {
            ESP_LOGW(TAG, "串口 factory → 擦身份重启");
            nvs_flash_erase();
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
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
    xTaskCreate(cli_task, "cli", 4096, NULL, 3, NULL);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    for (int i = 0; i < 6; i++) s_mac_air[i] = mac[5 - i];

    miot_port_esp32_crypto_init();
    fcnt_load();
    vals_load();

    ESP_LOGI(TAG, "===== 领普温湿度计 KS2（linp.sensor_ht.ks2bb / 0x%04X）=====", KS2_PID);
    ESP_LOGI(TAG, "用法：米家 App → + → 添加设备 → 领普温湿度计 KS2 → 绑定");
    ESP_LOGI(TAG, "      串口 temp <f> / hum <n> / batt <n> / click / double / hold / objbatt <hex> / info / factory");

    memset(&s_port, 0, sizeof(s_port));
    s_port.send_notify = gatt_miot_notify_spec;
    s_port.time_now    = port_time_now;
    s_port.random      = port_random;
    s_port.log         = port_log;

    miot_device_init(&s_dev, &s_port);
    miot_device_attach(&s_dev, s_props, sizeof(s_props) / sizeof(s_props[0]),
                       dev_on_get, dev_on_set, NULL);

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

    if (nimble_port_init() != ESP_OK) { ESP_LOGE(TAG, "蓝牙协议栈初始化失败"); return; }
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = NULL;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(KS2_NAME);
    gatt_miot_register_svcs();
    gatt_miot_bind(&s_auth, &s_dev);
    gatt_miot_set_pid(KS2_PID);
    ble_att_set_preferred_mtu(247);

    nimble_port_freertos_init(host_task);

    uint32_t last_adv = 0;

    for (;;) {
        uint32_t t = now_ms();
        miot_auth_poll(&s_auth, t);

        if (s_auth.logged_in && !s_logged_in) {
            s_logged_in = 1;
            miot_device_set_session_keys(&s_dev, miot_auth_session_keys(&s_auth));
            ESP_LOGI(TAG, "*** 会话建立（spec 通道就绪）***");
            miot_device_send_version_reply(&s_dev, s_dev.tid++);
            push_all_props();
        }

        if (s_auth.bound != s_was_bound) {
            s_was_bound = s_auth.bound;
            ESP_LOGI(TAG, "*** %s ***", s_was_bound ? "绑定成功，广播切到已绑定形态"
                                                     : "绑定状态被清除");
            build_frame();
            adv_refresh();
        }

        {
            bool win_now = win_active();
            if (s_win_prev && !win_now) { build_frame(); adv_refresh(); }
            s_win_prev = win_now;
        }

        /* 按键事件期结束 → 回到温湿度/电量轮播 */
        if (s_btn_obj && (int32_t)(t - s_btn_until) >= 0) {
            ESP_LOGI(TAG, "按键事件结束（0x%04X %s）→ 回到三槽轮播", s_btn_obj, s_btn_name);
            s_btn_obj = 0;
            s_fcnt++;
            if (build_frame() >= 0) adv_refresh();
        }

        /* 空闲三槽轮播（温度 → 湿度 → 电量） */
        if (!gatt_miot_is_connected() && !s_btn_obj && (t - last_adv) >= ADV_PERIOD_MS) {
            last_adv = t;
            s_slot = (s_slot + 1) % KS2_SLOTS;
            s_fcnt++;
            if ((s_fcnt % 10) == 0) fcnt_save();
            if (build_frame() >= 0) adv_refresh();
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

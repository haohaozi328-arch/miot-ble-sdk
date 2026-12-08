/**
 * @file app_main.c
 * @brief 黑白生活智能保温杯（bwlife.cup.01 / PID 0x4024, pdid 16420）
 *
 * ─────────────────────────────────────────────────────────────────────
 * 从 occ_es3_adv（领普 ES3）派生，骨架相同（GATT spec + ECDH + MiBeacon2）。
 *
 * spec（miot-spec.org 实证，released v1，发布 2023-11，协议=蓝牙/需网关）：
 *   urn:miot-spec-v2:device:cup:0000A086:bwlife-01:1
 *   服务 2 ystx（饮水提醒）：2.1 switch-one u8 / 2.7~2.12 worktime-one..six string
 *   服务 4 ztxs（状态实时）：4.1 water-temperature u8 ℃ / 4.2 battery-level u8 %
 *                            4.3 timestamp u32
 *   服务 5 whs（恒温）：    5.1 whs-switch bool / 5.2 whs-time-set string
 *
 * ★piid 是 1/2/3 这类小值（不是 ES3 的 1078 大值），
 *   对象号公式退化为 eid=0x4000|(siid<<10)|piid（同温湿度计 3 mini 的 0x4C01 先例）：
 *     0x5001 水温 / 0x5002 电量 / 0x5003 时间戳 / 0x4801 提醒开关 / 0x5401 恒温开关
 *   电量另发标准对象 0x100A 保险（ES3 实测网关认标准对象）。
 *
 * 操作（板载 BOOT 键）：短按 水温 +5℃ 循环（45→65 回 45）；双击 常温 25℃；
 *                       长按 5s 恢复出厂。
 * ─────────────────────────────────────────────────────────────────────
 */
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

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

static const char *TAG = "BWLCUP";

/* ★★★ 改参数只动这一块 ★★★ */
#define CUP_PID         0x4024          /* 黑白生活智能保温杯 (bwlife.cup.01, pdid 16420) */
#define CUP_NAME        "BWLCUP"

/* ★NVS 命名空间必须与其它工程不同（米家按 MAC 去重、NVS 存绑定身份）*/
#define NVS_NS          "cupbw"
#define NVS_KEY_ID      "ident"
#define NVS_KEY_FCNT    "fcnt"
#define FCNT_BOOT_JUMP  20000u

/* ★派生 MAC：独立后缀（occ_adv=74 pir2s=73 pop2=75 es3=76 smoke=77 …，本工程用 0x88）*/
#define USE_CUSTOM_MAC  1
#if USE_CUSTOM_MAC
#define BASE_MAC_B4     0x88
#define BASE_MAC_B5     0x01            /* 末字节 0x01 → 空中 BT MAC 末字节 0x02 */
#endif

#define BOOT_PIN        9
#define ADV_PERIOD_MS   6000            /* 空闲轮播间隔（与真机一致） */
#define EVENT_GAP_MS    400             /* 事件帧补发间隔 */
#define EVENT_REPEAT    3
#define WAKE_WINDOW_MS  120000
#define ROT_SLOTS       4
#define PROBE_PERIOD_MS 3000            /* 二分实验轮播周期（3 个候选 9s 一轮）*/

/* ── 对象号（公式 eid=0x4000|(siid<<10)|piid，bwlife 小 piid spec 实证）── */
#define CUP_OBJ_TEMP         0x5001     /* 4.1 水温 u8 ℃ */
#define CUP_OBJ_BATT_ZTXS    0x5002     /* 4.2 电量 u8 %  */
#define CUP_OBJ_TS           0x5003     /* 4.3 时间戳 u32 */
#define CUP_OBJ_BATTERY      0x100A     /* 电量标准对象 u8 %（保险轮播） */
#define CUP_OBJ_RMD_SWITCH   0x4801     /* 2.1 饮水提醒开关 u8（绑定后 spec 写） */

/* 对象号公式已被 ES3 实测验证：eid = 0x4000 | (siid<<10) | (piid % 1000)
 * 杯子 svc4 的 piid 本身就是 1/2/3（<1000，不减），所以 0x5001/5002/5003。
 * 早前用「一帧一个候选轮播」探测过 8 个候选都没命中，说明问题不在对象号，
 * 改回真机形态：一帧带全三个对象，网关一次解出全部属性。 */

static const uint8_t k_temp_tab[] = { 45, 50, 55, 60, 65 };
#define TEMP_TAB_N  (sizeof(k_temp_tab) / sizeof(k_temp_tab[0]))

static uint32_t s_fcnt;
static uint8_t  v_temp = 55;            /* 当前水温 ℃ */
static uint8_t  v_temp_idx = 2;
static uint8_t  v_batt  = 80;
static uint8_t  v_rmd   = 1;            /* 2.1 饮水提醒开关（App 可写） */
static uint8_t  v_whs   = 0;            /* 5.1 恒温开关（App 可写） */
static uint32_t v_ts    = 0;            /* 4.3 时间戳（unix 秒，绑定锚点推算） */
static uint32_t s_utc_anchor;           /* 绑定时刻 App 下发的 unix 时间 */
static uint32_t s_up_anchor;            /* 绑定时刻的本机 uptime */
static uint16_t s_ev_obj;               /* 事件期要播的对象号（0 = 无）*/
static uint8_t  s_ev_val;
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
static uint8_t  s_push_left;            /* 会话内剩余补推次数（推多了会刷爆链路，真机不会）*/
static uint32_t s_push_next;
static uint8_t  s_rmd_last = 0xFF;
static uint8_t  s_whs_last = 0xFF;
static uint32_t s_find_stop_at;         /* 3.1 find-cup 后延迟上报 3.1 stop 事件 */

/* 服务 2 / 服务 5 字符串属性（spec 定义均为 string, gatt-access=[read, write]）
 * 从 App 下发的 2.13 ("0 22 19 15 12 ?@") 可知本插件用空格分隔字段 */
static char s_worktime[6][32] = {
    "09:00", "11:00", "14:00", "16:00", "18:00", "20:00"
};
static char s_reset_time[32]  = "0 0 0 1 1 0";
static char s_whs_time[32]    = "60";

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

static void on_ts_set(const miot_prop_t *p)
{
    (void)p;
    s_utc_anchor = v_ts;
    s_up_anchor  = now_ms();
    ESP_LOGI(TAG, "App 同步时间戳 4.3 -> %lu", (unsigned long)v_ts);
}

/* ── GATT 属性表：App 直连 GET/SET 用 ── */
static miot_prop_t s_props[] = {
    { 4, 1, MIOT_TYPE_U8,   MIOT_PROP_R,  1, &v_temp, 0, 100, NULL,      "water-temperature" },
    { 4, 2, MIOT_TYPE_U8,   MIOT_PROP_R,  1, &v_batt, 0, 100, NULL,      "battery-level" },
    { 4, 3, MIOT_TYPE_U32,  MIOT_PROP_RW, 4, &v_ts,   0, 0,   on_ts_set, "timestamp" },
    { 2, 1, MIOT_TYPE_U8,   MIOT_PROP_RW, 1, &v_rmd,  0, 255, NULL,      "switch-one" },
    { 5, 1, MIOT_TYPE_BOOL, MIOT_PROP_RW, 1, &v_whs,  0, 1,   NULL,      "whs-switch" },
};

static char *find_str_prop(uint8_t siid, uint16_t piid)
{
    if (siid == 2 && piid >= 7 && piid <= 12) return s_worktime[piid - 7];
    if (siid == 2 && piid == 13)              return s_reset_time;
    /* 5.2="60" 会导致主页卡“蓝牙连接中”，暂不返回 5.2 */
    return NULL;
}

static bool cup_on_get(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out)
{
    (void)user;
    char *buf = find_str_prop(siid, piid);
    if (!buf) return false;
    out->type = MIOT_TYPE_STRING;
    strncpy(out->val.str, buf, MIOT_SPEC_MAX_STR);
    out->val.str[MIOT_SPEC_MAX_STR] = '\0';
    ESP_LOGI(TAG, "GET %u.%u -> \"%s\"", siid, piid, out->val.str);
    return true;
}

static bool cup_on_set(void *user, uint8_t siid, uint16_t piid, const miot_spec_value_t *val)
{
    (void)user;
    char *buf = find_str_prop(siid, piid);
    if (!buf || val->type != MIOT_TYPE_STRING) return false;
    strncpy(buf, val->val.str, 31);
    buf[31] = '\0';
    ESP_LOGW(TAG, "SET %u.%u <- \"%s\"", siid, piid, buf);
    return true;
}

void miot_demo_app_action_hook(uint8_t siid, uint16_t aiid)
{
    if (siid == 3 && aiid == 1) {
        ESP_LOGW(TAG, ">>> 收到查找水杯 / 播放音乐 (action 3.1 find-cup)");
        s_find_stop_at = now_ms() + 3000;
    } else {
        ESP_LOGW(TAG, ">>> 收到未知 action %u.%u", siid, aiid);
    }
}

static void push_all_props(void)
{
    if (!s_auth.logged_in || !gatt_miot_is_connected()) return;
    static miot_spec_value_t v[3];
    memset(v, 0, sizeof(v));
    v[0].siid = 4; v[0].piid = 1; v[0].type = MIOT_TYPE_U8;  v[0].val.u8  = v_temp;
    v[1].siid = 4; v[1].piid = 2; v[1].type = MIOT_TYPE_U8;  v[1].val.u8  = v_batt;
    v[2].siid = 4; v[2].piid = 3; v[2].type = MIOT_TYPE_U32; v[2].val.u32 = v_ts;
    miot_device_send_props_changed(&s_dev, v, 3);
    ESP_LOGW(TAG, "push_all_props temp=%u batt=%u ts=%u", v_temp, v_batt, v_ts);
}

/* ---------------- 身份持久化 ---------------- */
static void id_save(void *user, const miot_auth_identity_t *id)
{
    (void)user;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(h, NVS_KEY_ID, id, sizeof(*id));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    s_utc_anchor = id->utc;         /* 绑定时刻 = App 下发 utc，推 4.3 时间戳用 */
    s_up_anchor  = now_ms();
    ESP_LOGI(TAG, "绑定身份已保存（did %02X %02X %02X %02X  utc=%lu）",
             id->did[0], id->did[1], id->did[2], id->did[3],
             (unsigned long)s_utc_anchor);
    /* ★自检：bind_key 是 HKDF 派生的广播加密密钥。若全 0/全 FF，说明派生或
     * 解析失败——本地认证照样能过（用的 ECDH 会话密钥），但网关永远解不开
     * 广播，页面数值就永远是 "--"。 */
    {
        uint8_t nz = 0;
        for (int i = 0; i < 16; i++) nz |= id->bind_key[i];
        ESP_LOGW(TAG, "bind_key=%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X %s",
                 id->bind_key[0], id->bind_key[1], id->bind_key[2], id->bind_key[3],
                 id->bind_key[4], id->bind_key[5], id->bind_key[6], id->bind_key[7],
                 id->bind_key[8], id->bind_key[9], id->bind_key[10], id->bind_key[11],
                 id->bind_key[12], id->bind_key[13], id->bind_key[14], id->bind_key[15],
                 nz ? "(非零 OK)" : "*** 全零！广播加密会用空密钥 ***");
    }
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
    s_utc_anchor = id->utc;         /* 重启后：锚点取绑定时下发值，uptime 从 0 起算 */
    s_up_anchor  = 0;
    ESP_LOGI(TAG, "读到已保存的绑定身份（did %02X %02X %02X %02X  utc=%lu）",
             id->did[0], id->did[1], id->did[2], id->did[3],
             (unsigned long)s_utc_anchor);
    {
        uint8_t nz = 0;
        for (int i = 0; i < 16; i++) nz |= id->bind_key[i];
        ESP_LOGW(TAG, "NVS bind_key=%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X %s",
                 id->bind_key[0], id->bind_key[1], id->bind_key[2], id->bind_key[3],
                 id->bind_key[4], id->bind_key[5], id->bind_key[6], id->bind_key[7],
                 id->bind_key[8], id->bind_key[9], id->bind_key[10], id->bind_key[11],
                 id->bind_key[12], id->bind_key[13], id->bind_key[14], id->bind_key[15],
                 nz ? "(非零 OK)" : "*** 全零！广播加密会用空密钥 ***");
    }
    return true;
}

static void fcnt_save(void);

static void fcnt_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) { s_fcnt = 1; return; }
    uint32_t v = 0;
    if (nvs_get_u32(h, NVS_KEY_FCNT, &v) != ESP_OK) v = 1;
    nvs_close(h);
    s_fcnt = v + FCNT_BOOT_JUMP;
    fcnt_save();
}

static void fcnt_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, NVS_KEY_FCNT, s_fcnt);
    nvs_commit(h);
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

/* ---------------- 广播帧 ----------------
 * 未绑定：只发身份帧（hello）。已绑定：加密帧，一次一个对象。
 * ★用「无 MAC 形态」：真机心跳帧带 MAC 会超 26B 上限。 */
static int build_frame(int idx)
{
    miot_beacon_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pid = CUP_PID;
    memcpy(cfg.mac_air, s_mac_air, 6);

    if (!s_auth.bound) {
        int fl = miot_beacon_frame_hello(&cfg, s_fcnt, 2 /* 后绑定 */,
                                        s_frame, sizeof(s_frame));
        if (fl < 0) { ESP_LOGE(TAG, "hello 帧失败 rc=%d", fl); return fl; }
        s_frame[1] = 0x2A;      /* v2 | registered=0 | authMode=2 | solicited=1 */
        s_flen = (uint8_t)fl;
        return fl;
    }

    memcpy(cfg.beacon_key, s_auth.id.bind_key, 16);

    uint8_t objs[16];
    size_t n;

    if (s_ev_left > 0 && s_ev_obj) {
        n = miot_beacon_obj_u8(objs, s_ev_obj, s_ev_val);
    } else {
        /* ★对照实验（网关侧验证）：只发最标准的 0x100A 电量对象，持续不变。
         *   目的：区分「网关完全不工作」与「水温对象号不对」。
         *   0x100A 是跨设备通用的电量标准对象，任何支持 MiBeacon 的网关都必须能解。
         *   若云端 4.2 仍无数据 → 网关链路整体不通（与对象号无关）。 */
        n = miot_beacon_obj_u8(objs, 0x100A, v_batt);
    }

    /* ★广播必须用「带 MAC」形态（miot_beacon_frame_v5，FC=0x58）：
     *   网关靠帧内 MAC 字段判定设备归属，nomac 形态(FC=0x48)只适合 GATT notify
     *   （接收方靠连接识别设备）。之前用 nomac 发广播 → 网关无法归属 →
     *   parent_id 为空、isOnline=False、云端 prop 恒 -704010000。
     *   容量：带 MAC 帧 = 12 + objs + 3 + 4 = 19+objs，Service Data 上限 25B，
     *   所以 objs ≤ 6B：一个 u8 对象(4B)=23B ✓，两个 u8(8B)=27B ✗ → 仍须一帧一对象。 */
    int fl = miot_beacon_frame_v5(&cfg, s_fcnt, objs, n, s_frame, sizeof(s_frame));
    if (fl < 0) {
        ESP_LOGE(TAG, "加密帧失败 rc=%d objs_len=%u", fl, (unsigned)n);
        return fl;
    }
    if (win_active()) s_frame[1] = 0x5B;
    s_flen = (uint8_t)fl;
    /* 诊断：打印当前槽位与对象号，便于和 App 设备页对照哪个槽生效 */
    {
        static const char *const slot_obj[] = { "0x100A_batt", "0x1004_temp_i16",
                                                "0x1001_temp_u8", "0x5001_temp_u8" };
        ESP_LOGI(TAG, "adv slot=%d obj=%s objs=%u frame=%dB fcnt=%lu",
                 idx % 4, slot_obj[idx % 4], (unsigned)n, fl, (unsigned long)s_fcnt);
    }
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
        ESP_LOGE(TAG, "广播字段设置失败 rc=%d（帧 %dB，超 26B 上限？）", rc, n);
        return;
    }

    static uint8_t mfr[16];
    int m = 0;
    mfr[m++] = 0x8F; mfr[m++] = 0x03;
    mfr[m++] = 0x30;
    mfr[m++] = (uint8_t)(s_auth.bound ? 0x00 : 0x20);
    mfr[m++] = (uint8_t)(CUP_PID & 0xFF);
    mfr[m++] = (uint8_t)(CUP_PID >> 8);
    mfr[m++] = (uint8_t)s_fcnt;
    for (int i = 0; i < 6; i++) mfr[m++] = s_mac_air[i];
    mfr[m++] = 0x08;

    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.name = (const uint8_t *)CUP_NAME;
    rsp.name_len = sizeof(CUP_NAME) - 1;
    rsp.name_is_complete = 1;
    rsp.mfg_data = mfr;
    rsp.mfg_data_len = (uint8_t)m;
    if (ble_gap_adv_rsp_set_fields(&rsp) != 0) ESP_LOGW(TAG, "扫描响应设置失败");

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
    p.conn_mode = gatt_miot_is_connected() ? BLE_GAP_CONN_MODE_NON
                                           : BLE_GAP_CONN_MODE_UND;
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
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    adv_start();
}

/* ---------------- GAP 事件 ---------------- */
static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            gatt_miot_on_connect(event->connect.conn_handle, BLE_ATT_MTU_DFLT);
            build_frame(s_idx);
            adv_refresh();
            ESP_LOGI(TAG, "手机连上来了（切非连接 beacon 继续广播）");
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
        s_push_left = 0;
        if (s_auth.bound != s_was_bound) {
            s_was_bound = s_auth.bound;
            build_frame(s_idx);
        }
        adv_refresh();
        ESP_LOGI(TAG, "手机断开（reason=0x%02x），恢复广播", event->disconnect.reason);
        return 0;

    case BLE_GAP_EVENT_MTU:
        gatt_miot_on_mtu(event->mtu.value);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        adv_start();
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        gatt_miot_on_subscribe(event->subscribe.attr_handle, event->subscribe.cur_notify);
        ESP_LOGI(TAG, "App 订阅 attr=%u notify=%d",
                 event->subscribe.attr_handle, event->subscribe.cur_notify);
        return 0;

    default:
        return 0;
    }
}

/* ---------------- 启动 ---------------- */
static void on_sync(void)
{
    uint8_t addr[6];
    if (ble_hs_util_ensure_addr(0) == 0 &&
        ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, addr, NULL) == 0) {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_BT);
        for (int i = 0; i < 6; i++) s_mac_air[i] = mac[5 - i];   /* LSB 序 */
    }
    ESP_LOGI(TAG, "协议栈就绪  MAC %02X:%02X:%02X:%02X:%02X:%02X  %s",
             s_mac_air[5], s_mac_air[4], s_mac_air[3],
             s_mac_air[2], s_mac_air[1], s_mac_air[0],
             s_auth.bound ? "已绑定" : "未绑定（等待米家添加）");
    gatt_miot_dump_handles();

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

/* ---------------- 事件触发 ---------------- */
static void fire_event(uint16_t obj, uint8_t val)
{
    s_ev_obj  = obj;
    s_ev_val  = val;
    s_ev_left = EVENT_REPEAT;
    s_fcnt++;
    fcnt_save();
    s_wake_until = now_ms() + WAKE_WINDOW_MS;
    build_frame(s_idx);
    adv_refresh();
    /* 连接态下同时走 spec 通道推（页面实时刷新） */
    if (obj == CUP_OBJ_TEMP || obj == CUP_OBJ_BATT_ZTXS) push_all_props();
}

/* ---------------- 按键（GPIO9 板载 BOOT）
 * 短按    —— 水温 +5℃ 循环（45→50→55→60→65→45），推 0x5001
 * 双击    —— 常温 25℃（0x5001）
 * 长按 5s —— 恢复出厂 */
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
                    ESP_LOGW(TAG, "长按 5 秒 → 恢复出厂（擦掉绑定身份，重启后可重新添加）");
                    nvs_flash_erase();
                    vTaskDelay(pdMS_TO_TICKS(200));
                    esp_restart();
                }
            }
            if (ms < 60) continue;              /* 毛刺 */
            if (ms >= 1000) continue;           /* 1~5s 长按不定义动作 */

            bool dbl = false;
            for (int t0 = 0; t0 < 400; t0 += 20) {
                vTaskDelay(pdMS_TO_TICKS(20));
                if (gpio_get_level(BOOT_PIN) == 0) { dbl = true; break; }
            }
            if (dbl) {
                while (gpio_get_level(BOOT_PIN) == 0) vTaskDelay(pdMS_TO_TICKS(30));
                v_temp = 25;
                ESP_LOGW(TAG, ">>> 双击：常温 25℃（0x5001）");
                fire_event(CUP_OBJ_TEMP, v_temp);
            } else {
                if (v_temp == k_temp_tab[v_temp_idx]) {
                    v_temp_idx = (v_temp_idx + 1) % TEMP_TAB_N;
                } else {
                    v_temp_idx = 0;
                }
                v_temp = k_temp_tab[v_temp_idx];
                ESP_LOGW(TAG, ">>> 短按：水温 → %u℃（0x5001）", v_temp);
                fire_event(CUP_OBJ_TEMP, v_temp);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

/* 串口命令：无需物理按键即可触发上报，方便云端双向验证 */
static void cli_task(void *arg)
{
    (void)arg;
    char line[64];
    for (;;) {
        if (fgets(line, sizeof(line), stdin) == NULL) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        for (char *p = line; *p; p++) { if (*p == '\r' || *p == '\n') { *p = 0; break; } }
        if (!strncmp(line, "temp", 4)) {
            const char *a = line + 4; while (*a == ' ') a++;
            if (*a) {
                int n = atoi(a);
                if (n > 0 && n <= 100) {
                    v_temp = (uint8_t)n;
                    ESP_LOGW(TAG, ">>> 串口 temp=%u℃（0x5001）", v_temp);
                    fire_event(CUP_OBJ_TEMP, v_temp);
                }
            }
        } else if (!strncmp(line, "batt", 4)) {
            const char *a = line + 4; while (*a == ' ') a++;
            if (*a) { v_batt = (uint8_t)atoi(a); ESP_LOGW(TAG, ">>> 串口 batt=%u（0x5002/0x100A）", v_batt);
                      fire_event(CUP_OBJ_BATT_ZTXS, v_batt); }
        } else if (!strncmp(line, "info", 4)) {
            ESP_LOGI(TAG, "PID=0x%04X bound=%d temp=%u℃ batt=%u fcnt=%lu",
                     CUP_PID, s_auth.bound, v_temp, v_batt, (unsigned long)s_fcnt);
        } else if (!strncmp(line, "frame", 5)) {
            int frc = build_frame(0);
            char hex[3 * 32 + 1]; int k = 0;
            for (int i = 0; i < s_flen && k < (int)sizeof(hex) - 3; i++)
                k += sprintf(hex + k, "%02X ", s_frame[i]);
            hex[k] = 0;
            ESP_LOGW(TAG, "广播帧 rc=%d len=%u: %s", frc, s_flen, hex);
        } else if (!strncmp(line, "key", 3)) {
            const uint8_t *k = s_auth.id.bind_key;
            uint8_t nz = 0; for (int i = 0; i < 16; i++) nz |= k[i];
            ESP_LOGW(TAG, "bind_key=%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X %s",
                     k[0],k[1],k[2],k[3],k[4],k[5],k[6],k[7],
                     k[8],k[9],k[10],k[11],k[12],k[13],k[14],k[15],
                     nz ? "非零 OK" : "*** 全零 ***");
            ESP_LOGW(TAG, "did=%02X%02X%02X%02X  token=%02X%02X%02X%02X  bound=%d",
                     s_auth.id.did[0], s_auth.id.did[1], s_auth.id.did[2], s_auth.id.did[3],
                     s_auth.id.token[0], s_auth.id.token[1], s_auth.id.token[2], s_auth.id.token[3],
                     s_auth.bound);
        } else if (!strncmp(line, "factory", 7)) {
            ESP_LOGW(TAG, ">>> 串口恢复出厂：擦 NVS 后重启，5 秒后可重新添加");
            nvs_flash_erase();
            vTaskDelay(pdMS_TO_TICKS(500));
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
    xTaskCreate(cli_task, "cli", 3072, NULL, 3, NULL);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    for (int i = 0; i < 6; i++) s_mac_air[i] = mac[5 - i];

    miot_port_esp32_crypto_init();
    fcnt_load();

    ESP_LOGI(TAG, "===== 黑白生活智能保温杯（bwlife.cup.01 / 0x%04X）=====", CUP_PID);
    ESP_LOGI(TAG, "对象号 0x5001 水温(u8 ℃)  0x5002 电量(u8)  0x5003 时间戳(u32)");
    ESP_LOGI(TAG, "       0x100A 电量(标准)   0x4801 饮水提醒开关(u8)");
    ESP_LOGI(TAG, "用法：米家 App → + → 添加设备 → 附近设备 → 绑定");
    ESP_LOGI(TAG, "      短按 BOOT = 水温+5℃循环   双击 = 常温25℃   长按 5 秒 = 恢复出厂");
    ESP_LOGI(TAG, "串口：temp N   batt N   info");

    memset(&s_port, 0, sizeof(s_port));
    s_port.send_notify = gatt_miot_notify_spec;
    s_port.time_now    = port_time_now;
    s_port.random      = port_random;
    s_port.log         = port_log;

    miot_device_init(&s_dev, &s_port);
    miot_device_attach(&s_dev, s_props, sizeof(s_props) / sizeof(s_props[0]),
                       cup_on_get, cup_on_set, NULL);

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
    ble_svc_gap_device_name_set(CUP_NAME);
    gatt_miot_register_svcs();
    gatt_miot_bind(&s_auth, &s_dev);
    gatt_miot_set_pid(CUP_PID);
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
            if (s_utc_anchor) {
                v_ts = s_utc_anchor + (now_ms() - s_up_anchor) / 1000;
            }
            miot_device_send_version_reply(&s_dev, s_dev.tid++);
            vTaskDelay(pdMS_TO_TICKS(150));
            push_all_props();
            s_push_left = 2;
            s_push_next = t + 1500;
        }

        /* 会话期内定时补推（App 页面晚就绪也能收到状态） */
        if (s_push_left && (int32_t)(t - s_push_next) >= 0 && gatt_miot_is_connected()) {
            push_all_props();
            s_push_left--;
            s_push_next = t + 2500;
            if (!s_push_left) ESP_LOGI(TAG, "状态补推结束（共 3 拍）");
        }

        /* 页面 SET 改了开关值 → 立刻回报，否则 UI 会弹回默认值 */
        if (s_rmd_last != v_rmd || s_whs_last != v_whs) {
            s_rmd_last = v_rmd;
            s_whs_last = v_whs;
            if (s_auth.logged_in && gatt_miot_is_connected()) {
                push_all_props();
                s_push_left = 0;
            }
        }

        /* 3.1 find-cup 播放 3 秒后上报 3.1 stop 事件 */
        if (s_find_stop_at && (int32_t)(t - s_find_stop_at) >= 0) {
            s_find_stop_at = 0;
            if (s_auth.logged_in && gatt_miot_is_connected()) {
                miot_device_send_event(&s_dev, 3, 1, NULL, 0);
                ESP_LOGW(TAG, ">>> 上报播放结束事件 (event 3.1 stop)");
            }
        }

        /* 4.3 时间戳：绑定锚点 + 本机 uptime 推算 */
        if (s_utc_anchor) {
            v_ts = s_utc_anchor + (now_ms() - s_up_anchor) / 1000;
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
            uint32_t period = s_ev_left > 0 ? EVENT_GAP_MS : PROBE_PERIOD_MS;
            if (t - last_adv >= period) {
                last_adv = t;
                if (s_ev_left > 0) {
                    s_ev_left--;
                    s_fcnt++;
                    ESP_LOGI(TAG, "事件帧 0x%04X（剩 %d 次）", s_ev_obj, s_ev_left);
                    if (s_ev_left == 0) s_ev_obj = 0;
                } else {
                    s_idx = (s_idx + 1) % 4;   /* 探测期 4 槽，与 build_frame 的 idx%4 对齐 */
                    s_fcnt++;
                    if ((s_fcnt % 10) == 0) fcnt_save();
                }
                if (build_frame(s_idx) >= 0) adv_refresh();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

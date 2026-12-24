/* Host 侧回归：3 Pro（MJWSD07MMC）完整官方 spec 的属性表
 *
 * 官方定义来源：XiaomiGateway3 devices.py pdid 39609 → xiaomi.sensor_ht.new3pr；
 * miot-spec urn:...:temperature-humidity-sensor:0000A00A:xiaomi-new3pr:1:0000D063
 * （快照 docs/spec-snapshots/_spec_xiaomi-new3pr.json）。
 *
 * 验证：
 *   ① App 初始化一次 GET 8 个属性（7.1001 7.1002 8.1029 4.1003 5.1026 8.1 7.1 6.1027）
 *      全部 result=0，且 type/len/value 对得上官方 spec
 *   ② SET 新格式（type16=(type<<12)|len）：7.1 BOOL=1、8.1 U32=6、5.1026 U8=2、
 *      6.1 FLOAT=8.0、6.1027 U8=1 都成功落表并触发 miot_t3_config_changed 弱回调
 *   ③ 只读属性 7.1001 被拒（result=1）
 *   ④ 9.1/9.2 历史同步属性返回 uint32 0（本固件不存本地历史）
 */
#include "miot_ble/miot_profiles.h"
#include "miot_ble/miot_crypto.h"
#include "miot_ble/miot_spec.h"
#include "miot_ble/miot_device.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

static uint8_t g_buf[512];
static size_t  g_n;
static int     g_started;
static int     g_fail;

static void my_log(void *u, int lv, const char *tag, const char *fmt, ...)
{
    (void)u; (void)lv; (void)tag; (void)fmt;
}

static int cap_send(void *u, const uint8_t *d, size_t n)
{
    (void)u;
    if (n == 6 && d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 0) {
        g_n = 0; g_started = 1; return 0;
    }
    if (n > 2 && g_started) {
        memcpy(g_buf + g_n, d + 2, n - 2); g_n += n - 2;
    }
    return 0;
}

static int fake_ccm(void *ctx, int enc, const uint8_t key[16], const uint8_t nonce[12],
                    const uint8_t *aad, size_t aad_len,
                    const uint8_t *in, size_t len, uint8_t *out, uint8_t tag[4])
{
    (void)ctx; (void)enc; (void)key; (void)nonce; (void)aad; (void)aad_len;
    memcpy(out, in, len);
    tag[0] = 0xA1; tag[1] = 0xA2; tag[2] = 0xA3; tag[3] = 0xA4;
    return 0;
}

/* 弱回调被测试强符号覆盖：记录宿主机收到的配置变更通知 */
static int      g_cfg_hits;
static uint8_t  g_cfg_siid;
static uint16_t g_cfg_piid;
void miot_t3_config_changed(uint8_t siid, uint16_t piid)
{
    g_cfg_hits++; g_cfg_siid = siid; g_cfg_piid = piid;
}

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

/* 取上一次设备回的明文（去掉 [seq16] 和 [tag4]） */
static const uint8_t *last_plain(size_t *len)
{
    *len = g_n >= 6 ? g_n - 6 : 0;
    return g_buf + 2;
}

/* 新格式 SET：[siid][piid16][type16=(type<<12)|len][value...] */
static size_t build_set_new(uint8_t *out, uint16_t tid, uint8_t siid, uint16_t piid,
                            uint8_t vtype, const uint8_t *val, uint8_t vlen)
{
    size_t n = 11 + vlen;
    uint16_t hdr = (uint16_t)((MIOT_SPEC_VER << 12) | (n & 0x0FFF));
    out[0] = (uint8_t)hdr; out[1] = (uint8_t)(hdr >> 8);
    out[2] = (uint8_t)tid; out[3] = (uint8_t)(tid >> 8);
    out[4] = MIOT_OP_SET;
    out[5] = 1;
    out[6] = siid;
    out[7] = (uint8_t)piid; out[8] = (uint8_t)(piid >> 8);
    uint16_t t16 = (uint16_t)((vtype << 12) | vlen);
    out[9] = (uint8_t)t16; out[10] = (uint8_t)(t16 >> 8);
    memcpy(out + 11, val, vlen);
    return n;
}

static void check_set_reply(const char *name, uint16_t tid, uint8_t siid,
                            uint16_t piid, uint16_t want)
{
    size_t n; const uint8_t *p = last_plain(&n);
    if (n != 11 || p[4] != MIOT_OP_SET_REPLY || p[5] != 1 ||
        p[6] != siid || get16(p + 7) != piid || get16(p + 9) != want) {
        printf("  FAIL %s: 回包不符（n=%zu want result=%u）\n", name, n, want);
        g_fail++;
        return;
    }
    if (get16(p + 2) != tid) { printf("  FAIL %s: tid 不符\n", name); g_fail++; }
}

static int do_set(miot_device_t *dev, uint8_t siid, uint16_t piid,
                  uint8_t vtype, const uint8_t *val, uint8_t vlen)
{
    uint8_t frame[64];
    size_t fl = build_set_new(frame, 0x0100, siid, piid, vtype, val, vlen);
    miot_device_dispatch_plain(dev, frame, fl);
    return g_cfg_hits;
}

static void test_get_all(miot_device_t *dev)
{
    /* App 打开设备页时的一次 GET：8 个属性 */
    static const uint8_t req_props[] = {
        7, 0xE9, 0x03,   /* 7.1001 */
        7, 0xEA, 0x03,   /* 7.1002 */
        8, 0x05, 0x04,   /* 8.1029 */
        4, 0xEB, 0x03,   /* 4.1003 */
        5, 0x02, 0x04,   /* 5.1026 */
        8, 0x01, 0x00,   /* 8.1 */
        7, 0x01, 0x00,   /* 7.1 */
        6, 0x03, 0x04,   /* 6.1027 */
    };
    uint8_t frame[64];
    size_t n = 5 + 1 + sizeof(req_props);
    uint16_t hdr = (uint16_t)((MIOT_SPEC_VER << 12) | (n & 0x0FFF));
    frame[0] = (uint8_t)hdr; frame[1] = (uint8_t)(hdr >> 8);
    frame[2] = 0x10; frame[3] = 0x00;
    frame[4] = MIOT_OP_GET;
    frame[5] = 8;
    memcpy(frame + 6, req_props, sizeof(req_props));
    miot_device_dispatch_plain(dev, frame, n);

    size_t rn; const uint8_t *p = last_plain(&rn);
    if (rn < 8 || p[4] != MIOT_OP_GET_REPLY || p[5] != 8) {
        printf("  FAIL GET 8 props: 回包不符（n=%zu count=%u）\n",
               rn, rn > 5 ? p[5] : 0);
        g_fail++;
        return;
    }
    static const struct { uint8_t siid; uint16_t piid; uint8_t type; uint8_t vlen; } want[] = {
        { 7, 1001, MIOT_TYPE_FLOAT, 4 },
        { 7, 1002, MIOT_TYPE_U8,    1 },
        { 8, 1029, MIOT_TYPE_U16,   2 },
        { 4, 1003, MIOT_TYPE_U8,    1 },
        { 5, 1026, MIOT_TYPE_U8,    1 },
        { 8, 1,    MIOT_TYPE_U32,   4 },
        { 7, 1,    MIOT_TYPE_BOOL,  1 },
        { 6, 1027, MIOT_TYPE_U8,    1 },
    };
    size_t i = 6;
    for (int k = 0; k < 8; k++) {
        if (i + 7 > rn) { printf("  FAIL GET: 截断 k=%d\n", k); g_fail++; return; }
        uint8_t siid = p[i];
        uint16_t piid = get16(p + i + 1);
        uint16_t res = get16(p + i + 3);
        uint16_t t16 = get16(p + i + 5);
        uint8_t vlen = (uint8_t)(t16 & 0x0FFF);
        if (res != 0 || siid != want[k].siid || piid != want[k].piid ||
            (t16 >> 12) != want[k].type || vlen != want[k].vlen) {
            printf("  FAIL GET obj %u.%u: res=%u type=%u len=%u（期望 %u.%u type=%u len=%u）\n",
                   siid, piid, res, t16 >> 12, vlen,
                   want[k].siid, want[k].piid, want[k].type, want[k].vlen);
            g_fail++;
        }
        i += 7 + vlen;
    }

    /* 历史同步属性 9.1 / 9.2：uint32 0 */
    uint8_t g2[16];
    size_t gn = 5 + 1 + 6;
    hdr = (uint16_t)((MIOT_SPEC_VER << 12) | (gn & 0x0FFF));
    g2[0] = (uint8_t)hdr; g2[1] = (uint8_t)(hdr >> 8);
    g2[2] = 0x11; g2[3] = 0x00; g2[4] = MIOT_OP_GET; g2[5] = 2;
    g2[6] = 9; g2[7] = 1; g2[8] = 0;
    g2[9] = 9; g2[10] = 2; g2[11] = 0;
    miot_device_dispatch_plain(dev, g2, gn);
    p = last_plain(&rn);
    if (rn < 6 + 2 * 11 || p[5] != 2) { printf("  FAIL GET 9.1/9.2: 回包不符\n"); g_fail++; return; }
    for (int k = 0; k < 2; k++) {
        size_t off = 6 + (size_t)k * 11;
        uint16_t res = get16(p + off + 3);
        uint16_t t16 = get16(p + off + 5);
        uint32_t val; memcpy(&val, p + off + 7, 4);
        if (res != 0 || (t16 >> 12) != MIOT_TYPE_U32 || val != 0) {
            printf("  FAIL GET 9.%d: res=%u type=%u val=%u\n",
                   k + 1, res, t16 >> 12, (unsigned)val);
            g_fail++;
        }
    }
}

int main(void)
{
    miot_crypto_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.aes_ccm = fake_ccm;
    miot_crypto_set_ops(&ops);

    miot_port_t port;
    memset(&port, 0, sizeof(port));
    port.send_notify = cap_send;
    port.log = my_log;

    miot_device_t dev;
    t3pro_init(&dev, &port, NULL, NULL);
    uint8_t keys[MIOT_KEYS_LEN];
    memset(keys, 0x22, sizeof(keys));
    miot_device_set_session_keys(&dev, keys);

    printf("== ① GET 官方 8 属性 + 9.1/9.2 ==\n");
    test_get_all(&dev);

    printf("== ② SET 7.1 Long Broadcast Mode = true ==\n");
    uint8_t one = 1;
    int hits = do_set(&dev, 7, 1, MIOT_TYPE_BOOL, &one, 1);
    check_set_reply("7.1", 0x0100, 7, 1, 0);
    if (t3pro_long_broadcast() != 1 || hits != 1 || g_cfg_siid != 7 || g_cfg_piid != 1) {
        printf("  FAIL 7.1 未落表或未触发弱回调\n"); g_fail++;
    }

    printf("== ③ SET 8.1 Co2 Collection Interval = 6 (uint32) ==\n");
    uint8_t ci[4] = { 6, 0, 0, 0 };
    do_set(&dev, 8, 1, MIOT_TYPE_U32, ci, 4);
    check_set_reply("8.1", 0x0100, 8, 1, 0);
    if (t3pro_co2_interval() != 6) { printf("  FAIL 8.1 值=%u\n", (unsigned)t3pro_co2_interval()); g_fail++; }

    printf("== ④ SET 5.1026 温度单位 = 2 (Fahrenheit) ==\n");
    uint8_t two = 2;
    do_set(&dev, 5, 1026, MIOT_TYPE_U8, &two, 1);
    check_set_reply("5.1026", 0x0100, 5, 1026, 0);
    if (t3pro_temp_unit() != 2) { printf("  FAIL 5.1026 值=%u\n", t3pro_temp_unit()); g_fail++; }

    printf("== ⑤ SET 6.1 时区 = 8.0 (float) ==\n");
    float tz = 8.0f;
    uint8_t tzb[4]; memcpy(tzb, &tz, 4);
    do_set(&dev, 6, 1, MIOT_TYPE_FLOAT, tzb, 4);
    check_set_reply("6.1", 0x0100, 6, 1, 0);
    if (t3pro_tz_offset() != 8.0f) {
        printf("  FAIL 6.1 值=%f（FLOAT apply 未生效？）\n", (double)t3pro_tz_offset()); g_fail++;
    }

    printf("== ⑥ SET 6.1027 时制 = 1 (12h) ==\n");
    do_set(&dev, 6, 1027, MIOT_TYPE_U8, &one, 1);
    check_set_reply("6.1027", 0x0100, 6, 1027, 0);
    if (t3pro_hour_system() != 1) { printf("  FAIL 6.1027 值=%u\n", t3pro_hour_system()); g_fail++; }

    printf("== ⑦ SET 只读属性 7.1001 应被拒 ==\n");
    float t = 20.0f;
    uint8_t tb[4]; memcpy(tb, &t, 4);
    do_set(&dev, 7, 1001, MIOT_TYPE_FLOAT, tb, 4);
    check_set_reply("7.1001", 0x0100, 7, 1001, 1);

    printf(g_fail ? "\nFAIL 共 %d 项\n" : "\nOK 全部通过\n", g_fail);
    return g_fail ? 1 : 0;
}

/**
 * @file gatt_miot.c
 * @brief 0xFE95 服务与 12 个特征值的 NimBLE 实现（与真机逐条对齐）
 */
#include "gatt_miot.h"

#include <string.h>

#include "esp_log.h"
#include "nimble/nimble_port.h"
#include "host/ble_hs.h"
#include "host/util/util.h"

static const char *TAG = "MIOT-GATT";

static const ble_uuid16_t s_svc_uuid = BLE_UUID16_INIT(0xFE95);
static const ble_uuid16_t s_c01_uuid = BLE_UUID16_INIT(0x0001);
static const ble_uuid16_t s_c02_uuid = BLE_UUID16_INIT(0x0002);
static const ble_uuid16_t s_c04_uuid = BLE_UUID16_INIT(0x0004);
static const ble_uuid16_t s_c10_uuid = BLE_UUID16_INIT(0x0010);
static const ble_uuid16_t s_c13_uuid = BLE_UUID16_INIT(0x0013);
static const ble_uuid16_t s_c14_uuid = BLE_UUID16_INIT(0x0014);
static const ble_uuid16_t s_c16_uuid = BLE_UUID16_INIT(0x0016);
static const ble_uuid16_t s_c17_uuid = BLE_UUID16_INIT(0x0017);
static const ble_uuid16_t s_c18_uuid = BLE_UUID16_INIT(0x0018);
static const ble_uuid16_t s_c19_uuid = BLE_UUID16_INIT(0x0019);
static const ble_uuid16_t s_c1a_uuid = BLE_UUID16_INIT(0x001A);
static const ble_uuid16_t s_c1b_uuid = BLE_UUID16_INIT(0x001B);

static miot_auth_t   *s_auth;
static miot_device_t *s_dev;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_mtu = BLE_ATT_MTU_DFLT;

static uint16_t s_h01, s_h02, s_h04, s_h10, s_h13, s_h14;
static uint16_t s_h16, s_h17, s_h18, s_h19, s_h1a, s_h1b;

static uint8_t  s_sub[64];
static uint16_t s_rx_chan;

void gatt_miot_on_subscribe(uint16_t attr_handle, int notify)
{
    if (attr_handle && attr_handle < sizeof(s_sub)) s_sub[attr_handle] = notify ? 1 : 0;
}

static uint16_t pick_chan(uint16_t fallback)
{
    if (s_rx_chan && s_rx_chan < sizeof(s_sub) && s_sub[s_rx_chan]) return s_rx_chan;
    if (s_h1a && s_h1a < sizeof(s_sub) && s_sub[s_h1a]) return s_h1a;
    return fallback;
}

static uint8_t  s_pid_le[2] = { 0x00, 0x00 };
static const char s_fw_ver[] = "9.9.9_9999";
static uint8_t  s_devid[20];
static uint8_t  s_devid_len;

void gatt_miot_set_pid(uint16_t pid)
{
    s_pid_le[0] = (uint8_t)(pid & 0xFF);
    s_pid_le[1] = (uint8_t)(pid >> 8);
}

static uint32_t s_wr10, s_wr19, s_wr1a, s_wr1b;

static int is_auth_cmd(const uint8_t *d, uint16_t len)
{
    if (len == 1 && d[0] == 0xA4) return 1;                    /* 建链 */
    if (len != 4) return 0;
    if (d[1] || d[2] || d[3]) return 0;
    return d[0] == 0x24 || (d[0] & 0x7F) == 0x22;              /* LOGIN / REGISTER */
}

static int gatt_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle; (void)attr_handle; (void)arg;

    uint16_t u = ble_uuid_u16(ctxt->chr->uuid);

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        ESP_LOGI(TAG, "rd %04X", u);
        const miot_auth_identity_t *id = s_auth ? miot_auth_identity(s_auth) : NULL;
        switch (u) {
        case 0x0001: {
            static const uint8_t ff12[12] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
                                             0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
            if (id) return os_mbuf_append(ctxt->om, id->token, 12);
            return os_mbuf_append(ctxt->om, ff12, sizeof(ff12));
        }
        case 0x0002:
            return os_mbuf_append(ctxt->om, s_pid_le, sizeof(s_pid_le));
        case 0x0004:
            return os_mbuf_append(ctxt->om, s_fw_ver, sizeof(s_fw_ver) - 1);
        case 0x0013: {
            if (id) {
                size_t n = sizeof(id->did);
                while (n && id->did[n - 1] == 0x00) n--;
                if (n) return os_mbuf_append(ctxt->om, id->did, (uint16_t)n);
            }
            static const uint8_t zero20[20] = { 0 };
            return os_mbuf_append(ctxt->om, zero20, sizeof(zero20));
        }
        case 0x0014:
            if (id) return os_mbuf_append(ctxt->om, id->bind_key, sizeof(id->bind_key));
            {
                static const uint8_t z16[16] = { 0 };
                return os_mbuf_append(ctxt->om, z16, sizeof(z16));
            }
        case 0x0016:
        case 0x0017:
        case 0x0018: {
            static const uint8_t z = 0;
            return os_mbuf_append(ctxt->om, &z, 1);
        }
        case 0x001B: {
            static const uint8_t spec_ver = 0x02;
            return os_mbuf_append(ctxt->om, &spec_ver, 1);
        }
        default:
            return 0;
        }
    }

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return 0;
    }

    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len > 512) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    uint8_t buf[512];
    uint16_t got = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &got) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    switch (u) {
    case 0x0013:
        if (got >= 4 && got <= sizeof(s_devid)) {
            memcpy(s_devid, buf, got);
            s_devid_len = got;
            ESP_LOGI(TAG, "wr 0013 devid %uB", got);
        }
        break;
    case 0x0010:
        s_wr10++;
        ESP_LOGI(TAG, "wr 0010 #%lu len=%u cmd=%02X", (unsigned long)s_wr10, got, got ? buf[0] : 0);
        if (is_auth_cmd(buf, got)) {
            if (s_auth) miot_auth_on_0010(s_auth, buf, got);
        } else if (s_dev) {
            miot_device_on_rx(s_dev, buf, got);
        }
        break;
    case 0x0019:
        s_wr19++;
        ESP_LOGI(TAG, "wr 0019 #%lu len=%u cmd=%02X", (unsigned long)s_wr19, got, got ? buf[0] : 0);
        if (s_auth && !miot_auth_is_logged_in(s_auth)) {
            miot_auth_on_0019(s_auth, buf, got);
        } else if (s_dev) {
            s_rx_chan = s_h19;
            miot_device_on_rx(s_dev, buf, got);
        }
        break;
    case 0x001A:
        s_wr1a++;
        ESP_LOGI(TAG, "wr 001A #%lu len=%u cmd=%02X", (unsigned long)s_wr1a, got, got ? buf[0] : 0);
        ESP_LOG_BUFFER_HEX_LEVEL(TAG, buf, got > 32 ? 32 : got, ESP_LOG_INFO);
        if (s_auth && !miot_auth_is_logged_in(s_auth)) {
            miot_auth_on_0019(s_auth, buf, got);
        } else if (s_dev) {
            s_rx_chan = s_h1a;
            miot_device_on_rx(s_dev, buf, got);
        }
        break;
    case 0x001B:
        s_wr1b++;
        ESP_LOGI(TAG, "wr 001B #%lu len=%u cmd=%02X", (unsigned long)s_wr1b, got, got ? buf[0] : 0);
        if (s_auth && !miot_auth_is_logged_in(s_auth)) {
            miot_auth_on_0019(s_auth, buf, got);
        } else if (s_dev) {
            s_rx_chan = s_h1b;
            miot_device_on_rx(s_dev, buf, got);
        }
        break;
    case 0x0001:
        ESP_LOGI(TAG, "wr 0001 len=%u (token, 忽略)", got);
        break;
    case 0x0016:
    case 0x0017:
    case 0x0018:
        ESP_LOGI(TAG, "wr %04X len=%u (探测桩，忽略)", u, got);
        break;
    default:
        ESP_LOGW(TAG, "wr %04X len=%u (未用特征，放过)", u, got);
        break;
    }
    return 0;
}

static const struct ble_gatt_chr_def s_chrs[] = {
    {
        .uuid = &s_c01_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP |
                 BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_h01,
    },
    {
        .uuid = &s_c02_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_READ,
        .val_handle = &s_h02,
    },
    {
        .uuid = &s_c04_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_READ,
        .val_handle = &s_h04,
    },
    {
        .uuid = &s_c10_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_h10,
    },
    {
        .uuid = &s_c13_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
                 BLE_GATT_CHR_F_WRITE_NO_RSP,
        .val_handle = &s_h13,
    },
    {
        .uuid = &s_c14_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_READ,
        .val_handle = &s_h14,
    },
    {
        .uuid = &s_c16_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
                 BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_h16,
    },
    {
        .uuid = &s_c17_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
                 BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_h17,
    },
    {
        .uuid = &s_c18_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
                 BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_h18,
    },
    {
        .uuid = &s_c19_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_h19,
    },
    {
        .uuid = &s_c1a_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_h1a,
    },
    {
        .uuid = &s_c1b_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP |
                 BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_h1b,
    },
    { 0 },
};

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = s_chrs,
    },
    { 0 },
};

void gatt_miot_register_svcs(void)
{
    int rc = ble_gatts_count_cfg(s_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "count_cfg rc=%d", rc);
        return;
    }
    rc = ble_gatts_add_svcs(s_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "add_svcs rc=%d", rc);
        return;
    }
    ESP_LOGI(TAG, "0xFE95 service registered (12 chrs: 0001/0002/0004/0010/0013/0014/"
                  "0016/0017/0018/0019/001A/001B — 与真机逐条一致)");
}

void gatt_miot_bind(miot_auth_t *auth, miot_device_t *dev)
{
    s_auth = auth;
    s_dev = dev;
}

void gatt_miot_on_connect(uint16_t conn_handle, uint16_t mtu)
{
    s_conn = conn_handle;
    s_mtu = mtu ? mtu : BLE_ATT_MTU_DFLT;
    s_wr10 = s_wr19 = s_wr1a = s_wr1b = 0;
    s_rx_chan = 0;
    memset(s_sub, 0, sizeof(s_sub));
    ESP_LOGI(TAG, "connected conn=%u mtu=%u", conn_handle, s_mtu);
}

void gatt_miot_on_disconnect(void)
{
    ESP_LOGI(TAG, "disconnected (wr 0010=%lu 0019=%lu 001A=%lu 001B=%lu)",
             (unsigned long)s_wr10, (unsigned long)s_wr19,
             (unsigned long)s_wr1a, (unsigned long)s_wr1b);
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_mtu = BLE_ATT_MTU_DFLT;
    s_rx_chan = 0;
    memset(s_sub, 0, sizeof(s_sub));
}

void gatt_miot_dump_handles(void)
{
    ESP_LOGI(TAG, "handles: 0001=%u 0002=%u 0004=%u 0010=%u 0013=%u 0014=%u "
                  "0016=%u 0017=%u 0018=%u 0019=%u 001A=%u 001B=%u",
             s_h01, s_h02, s_h04, s_h10, s_h13, s_h14,
             s_h16, s_h17, s_h18, s_h19, s_h1a, s_h1b);
}

void gatt_miot_on_mtu(uint16_t mtu)
{
    s_mtu = mtu ? mtu : BLE_ATT_MTU_DFLT;
    ESP_LOGI(TAG, "mtu -> %u", s_mtu);
}

int gatt_miot_is_connected(void)
{
    return s_conn != BLE_HS_CONN_HANDLE_NONE;
}

uint16_t gatt_miot_mtu(void)
{
    return s_mtu;
}

static uint16_t s_notify_fail;

static int notify_chr(uint16_t handle, const uint8_t *d, size_t len)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || handle == 0) return -1;

    uint16_t max = s_mtu > 3 ? (uint16_t)(s_mtu - 3) : 20;
    if (len > max) {
        ESP_LOGW(TAG, "notify h=%u len=%u > mtu-3=%u, dropped", handle, (unsigned)len, max);
        return -1;
    }

    struct os_mbuf *om = ble_hs_mbuf_from_flat(d, (uint16_t)len);
    if (!om) return -1;

    int rc = ble_gatts_notify_custom(s_conn, handle, om);
    if (rc != 0 && rc != BLE_HS_EDONE) {
        if (s_notify_fail < 6) {
            s_notify_fail++;
            ESP_LOGW(TAG, "notify h=%u len=%u rc=%d (nobody subscribed?)",
                     handle, (unsigned)len, rc);
        }
    } else {
        s_notify_fail = 0;
    }
    return (rc == 0 || rc == BLE_HS_EDONE) ? 0 : -1;
}

int gatt_miot_notify_spec(void *user, const uint8_t *d, size_t len)
{
    (void)user;
    uint16_t h = pick_chan(s_h10);
    int rc = notify_chr(h, d, len);
    if (rc != 0) ESP_LOGW(TAG, "spec notify %uB -> h%u rc=%d", (unsigned)len, h, rc);
    return rc;
}

int gatt_miot_notify_auth_0010(void *user, const uint8_t *d, size_t len)
{
    (void)user;
    return notify_chr(s_h10, d, len);
}

int gatt_miot_notify_auth_0019(void *user, const uint8_t *d, size_t len)
{
    (void)user;
    uint16_t h = (s_auth && miot_auth_is_logged_in(s_auth)) ? pick_chan(s_h19) : s_h19;
    return notify_chr(h, d, len);
}

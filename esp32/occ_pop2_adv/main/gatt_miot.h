/**
 * @file gatt_miot.h
 * @brief 米家 Spec v2 的 GATT 承载层（0xFE95 服务，12 特征完整版）
 */
#ifndef GATT_MIOT_H
#define GATT_MIOT_H

#include <stdint.h>
#include <stddef.h>
#include "miot_ble/miot_auth.h"
#include "miot_ble/miot_device.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 注册服务配置。必须在 nimble_port_init() 之后、host 同步前调用。 */
void gatt_miot_register_svcs(void);

/** 绑定状态机实例。之后所有写事件都投给它们。 */
void gatt_miot_bind(miot_auth_t *auth, miot_device_t *dev);

void gatt_miot_on_connect(uint16_t conn_handle, uint16_t mtu);
void gatt_miot_on_disconnect(void);
void gatt_miot_on_mtu(uint16_t mtu);

/** 打印特征的实际 attribute handle（排查 App 订阅到哪个通道用） */
void gatt_miot_dump_handles(void);

/** 当前是否有手机连着（决定要不要继续广播） */
int gatt_miot_is_connected(void);

/** 当前协商出来的 ATT MTU（23 = 没协商，单帧上限 20B；大帧发不出去时会 drop） */
uint16_t gatt_miot_mtu(void);

/** 记录 App 的订阅状态（BLE_GAP_EVENT_SUBSCRIBE 里调）。 */
void gatt_miot_on_subscribe(uint16_t attr_handle, int notify);

/** 设置 0x0002 Product ID 的只读值（App 用它确认型号） */
void gatt_miot_set_pid(uint16_t pid);

/** spec 通道 notify 出口，直接塞给 miot_port_t.send_notify */
int gatt_miot_notify_spec(void *user, const uint8_t *d, size_t len);

/** 认证通道 notify 出口，塞给 miot_auth_port_t.notify_0010 / notify_0019 */
int gatt_miot_notify_auth_0010(void *user, const uint8_t *d, size_t len);
int gatt_miot_notify_auth_0019(void *user, const uint8_t *d, size_t len);

#ifdef __cplusplus
}
#endif
#endif /* GATT_MIOT_H */

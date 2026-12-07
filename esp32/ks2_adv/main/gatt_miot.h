/**
 * @file gatt_miot.h
 * @brief 米家 Spec v2 的 GATT 承载层（0xFE95 服务）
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

void gatt_miot_register_svcs(void);
void gatt_miot_bind(miot_auth_t *auth, miot_device_t *dev);
void gatt_miot_on_connect(uint16_t conn_handle, uint16_t mtu);
void gatt_miot_on_disconnect(void);
void gatt_miot_on_mtu(uint16_t mtu);
void gatt_miot_dump_handles(void);
int  gatt_miot_is_connected(void);
uint16_t gatt_miot_mtu(void);
void gatt_miot_on_subscribe(uint16_t attr_handle, int notify);
void gatt_miot_set_pid(uint16_t pid);

int gatt_miot_notify_spec(void *user, const uint8_t *d, size_t len);
int gatt_miot_notify_auth_0010(void *user, const uint8_t *d, size_t len);
int gatt_miot_notify_auth_0019(void *user, const uint8_t *d, size_t len);

#ifdef __cplusplus
}
#endif
#endif /* GATT_MIOT_H */

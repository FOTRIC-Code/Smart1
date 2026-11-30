/* Internal to ble/ — include only from ble.c and ble_advertiser.c. */
#ifndef NET_APP_BLE_BLE_ADVERTISER_H
#define NET_APP_BLE_BLE_ADVERTISER_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define BLE_SERVICE_UUID "00001234-0000-1000-8000-00805F9B34FB"
#define BLE_CHR_WRITE_UUID "00001235-0000-1000-8000-00805F9B34FB"
#define BLE_CHR_NOTIFY_UUID "00001236-0000-1000-8000-00805F9B34FB"

typedef struct net_ble_advertisement {
	const char *device_id;
	const char *product_id;
	const char *model;
	const char *serial_no;
	const char *hotspot_ssid;
	const char *http_host;
	int http_port_no;
} net_ble_advertisement_t;

int net_ble_advertiser_start(const net_ble_advertisement_t *adv);
int net_ble_advertiser_stop(void);
/*
 * Drop in-process advertiser flags after bluetoothd was killed out from
 * under us. Does not talk to BlueZ or librkwifibt — the controller may
 * already be dead. A later net_ble_advertiser_start() must run real init.
 */
void net_ble_mark_externally_stopped(void);

/*
 * Close the stale rk_bt library session after an external bluetoothd
 * kill, forcing the next advertiser start through the full
 * rk_bt_init/GATT-registration path.  Call while bluetoothd is still
 * dead, i.e. before restarting the daemon — running the vendor
 * teardown against a freshly initialising daemon leaves it adapterless.
 */
void net_ble_close_stale_session(void);
/*
 * Disable LE advertising while bluetoothd is still up, so the controller
 * actually receives the stop. Killing bluetoothd afterwards does not
 * clear an advertisement the firmware is already sending.
 */
void net_ble_disable_advertising(void);
/*
 * True while BLE is in play: advertising, connected to a central, or holding
 * the stack open. Restarting the shared Wi-Fi/BT radio takes hci0 with it, so
 * callers that touch the combo must check this, not the advertising state.
 */
bool net_ble_is_running(void);

/**
 * Poll for deferred BLE provision requests.
 * Must be called from main loop context (not from BLE callback).
 * Returns true if a provision request was processed.
 */
bool net_ble_poll(void);

/**
 * Lightweight poll that only drains the BLE command queue and the
 * async wifi_sta_apply status poller.  Skips ble_poll_advertising_status()
 * which runs `bluetoothctl show` and triggers HCI activity that starves
 * the AIC8800DC Wi-Fi data plane via the coex timer.
 *
 * Call this from the main loop when Wi-Fi is connected to keep BLE
 * commands responsive without interfering with Wi-Fi traffic.
 */
bool net_ble_poll_commands(void);

/**
 * Send provision result back to phone via BLE notify.
 * Call after WiFi connect attempt completes.
 */
void net_ble_notify_provision_result(bool success, const char *ip);

/**
 * time_mono_us() when the provision SUCCESS response was queued to
 * bluetoothd, 0 if not sent yet. main.c uses it to stop BLE shortly
 * after the ack instead of waiting the full fallback (combo-chip coex).
 */
uint64_t net_ble_prov_success_sent_at_us(void);

/**
 * True while a BLE central session is currently attached.
 */
bool net_ble_has_connected_session(void);

/**
 * True while the bluetoothd daemon process is running (/proc check).
 */
bool net_ble_bluetoothd_alive(void);

/**
 * Push the final provision result notify right now, skipping the
 * poller's 1s granularity. Safe no-op when no async request is active.
 * Must be called from main-loop context.
 */
void net_ble_flush_async_result(void);

/**
 * Re-enable advertising after a failed AP start while keeping any connected
 * GATT session intact.
 */
void net_ble_resume_advertising(void);

/**
 * Directly clear all kernel MGMT advertising instances, legacy/ext LE
 * advertising, and connectable/discoverable scans on hci0 WITHOUT issuing
 * MGMT_OP_SET_POWERED(0) (which wedges AIC8800DC).
 */
void net_ble_quiesce_controller(void);

/**
 * Disconnect and remove all BlueZ Device1 objects under /org/bluez/hci0.
 * Must run while bluetoothd is still alive.
 */
void net_ble_disconnect_centrals(void);

#endif

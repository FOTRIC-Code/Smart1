#ifndef BLE_APP_BLE_H
#define BLE_APP_BLE_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

void ble_init(void);
void ble_poll(void);
void ble_poll_commands(void);
bool ble_is_running(void);
bool ble_has_connected_central(void);
bool ble_daemon_alive(void);
void ble_notify_provision_result(bool success, const char *ip);

/*
 * time_mono_us() when the GATT provision SUCCESS response was queued to
 * bluetoothd (0 = not sent). Used to time the early BLE shutdown.
 */
uint64_t ble_prov_success_sent_at_us(void);

/*
 * Push the final provision result notify immediately (main-loop context).
 * Called by the provision runner the moment the run state becomes final.
 */
void ble_flush_provision_result(void);

/*
 * Resume BLE advertising after a failed AP start without dropping an active
 * GATT central session.
 */
void ble_resume_advertising(void);

/*
 * Disconnect all BLE centrals now (bluetoothd must still be alive).
 * Frees the shared radio immediately instead of waiting for the link
 * supervision timeout after bluetoothd is killed.
 */
void ble_disconnect_centrals(void);

/*
 * AIC8800DC combo-chip coexistence: BLE and Wi-Fi share the same radio.
 * ble_stop()    — tear down BLE stack + kill bluetoothd so Wi-Fi can work.
 * ble_restart() — bring bluetoothd and BLE advertising back up.
 */
void ble_stop(void);
void ble_restart(void);
/*
 * Stop LE advertising while bluetoothd is still up, so the controller
 * actually receives the stop. Run this before ble_stop() for both AP
 * and STA provisioning: killing bluetoothd does not clear an
 * advertisement the firmware is already sending, and rebuilding wlan0
 * as managed (STA) does not either.
 */
void ble_stop_advertising(void);

#endif

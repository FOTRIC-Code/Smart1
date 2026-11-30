#include "ble/ble.h"

#include "ble/ble_advertiser.h"
#include "ble_config.h"
#include "libs/log/log.h"

#include <stdlib.h>
#include <unistd.h>

void ble_init(void)
{
	net_ble_advertisement_t adv = {
		.device_id = g_ble_config.hsi.id,
		.product_id = g_ble_config.hsi.brand,
		.model = g_ble_config.hsi.model,
		.serial_no = g_ble_config.hsi.serial_no,
		.hotspot_ssid = g_ble_config.provision.hotspot_ssid,
		.http_host = g_ble_config.provision.http_host[0] ?
				     g_ble_config.provision.http_host :
				     "192.168.4.1",
		.http_port_no = g_ble_config.provision.http_port_no ?
					g_ble_config.provision.http_port_no :
					BLE_DEFAULT_HTTP_PORT,
	};

	if (net_ble_advertiser_start(&adv) != 0)
		LOGW("BLE advertiser start failed");
}

void ble_poll(void)
{
	net_ble_poll();
}

void ble_poll_commands(void)
{
	net_ble_poll_commands();
}

bool ble_is_running(void)
{
	return net_ble_is_running();
}

bool ble_has_connected_central(void)
{
	return net_ble_has_connected_session();
}

bool ble_daemon_alive(void)
{
	return net_ble_bluetoothd_alive();
}

void ble_notify_provision_result(bool success, const char *ip)
{
	net_ble_notify_provision_result(success, ip);
}

uint64_t ble_prov_success_sent_at_us(void)
{
	return net_ble_prov_success_sent_at_us();
}

void ble_flush_provision_result(void)
{
	net_ble_flush_async_result();
}

void ble_resume_advertising(void)
{
	net_ble_resume_advertising();
}

void ble_disconnect_centrals(void)
{
	net_ble_disconnect_centrals();
}

/*
 * AIC8800DC combo-chip coexistence helpers.
 *
 * The AIC8800DC shares a single radio between Wi-Fi and BT.  When bluetoothd
 * is active (advertising / GATT connections), the Wi-Fi data plane stalls
 * (TX/RX = 0) and SoftAP beacons/handshakes are starved.
 */

void ble_stop(void)
{
	int wait_ms;

	/*
	 * AIC8800DC combo-chip: NEVER run `hciconfig hci0 down` or send
	 * SIGTERM (`S40bluetoothd stop`) to bluetoothd!
	 * BlueZ's SIGTERM handler calls adapter_shutdown() ->
	 * MGMT_OP_SET_POWERED(0) -> kernel hci_dev_do_close(), which is the
	 * exact same MGMT adapter_stop sequence as `hciconfig hci0 down` and
	 * permanently wedges AIC8800DC's HCI endpoint (every later btusb_open
	 * dies after ~2s with 0 HCI events, Powered never reaches yes).
	 * Always stop bluetoothd with SIGKILL (`killall -9 bluetoothd`).
	 */
	net_ble_disable_advertising();
	net_ble_close_stale_session();
	LOGI("ble_stop: killing bluetoothd (combo-chip coexistence)");
	(void)system("killall -9 bluetoothd >/dev/null 2>&1");
	(void)unlink("/var/run/bluetoothd.pid");
	net_ble_mark_externally_stopped();
	for (wait_ms = 0; wait_ms < 500 && net_ble_bluetoothd_alive();
	     wait_ms += 50)
		usleep(50 * 1000);
	/*
	 * Ensure the kernel/controller has zero active advertising sets or
	 * connectable/discoverable scans left on hci0 after bluetoothd dies
	 * (without MGMT_OP_SET_POWERED(0), which wedges AIC8800DC).
	 */
	net_ble_quiesce_controller();
	usleep(100 * 1000);
}

void ble_stop_advertising(void)
{
	net_ble_disable_advertising();
}

void ble_restart(void)
{
	LOGI("ble_restart: bringing BLE stack back up");
	/*
	 * Tear down any active or stale librkwifibt session BEFORE clearing
	 * in-process flags, then let ble_init() -> net_ble_advertiser_start()
	 * perform a single clean bluetoothd start, GATT registration, and
	 * advertisement bring-up without bouncing bluetoothd twice.
	 */
	net_ble_disable_advertising();
	net_ble_close_stale_session();
	net_ble_mark_externally_stopped();
	ble_init();
}

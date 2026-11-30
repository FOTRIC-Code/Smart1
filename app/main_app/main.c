/*
 * main_app — sole entry-point daemon for Parkia.Cube.
 *
 * Boot:
 *   - Load the combo-chip driver so wlan0 exists.
 *   - Already provisioned: stop bluetoothd, join the saved STA network
 *     or start the saved hotspot, then launch app_bin. The link is up
 *     before that process starts, so it does not race the restore.
 *   - Not provisioned: launch app_bin, then start BLE advertising and
 *     the wait-for-provision LED. main_app does not join a network or
 *     start a hotspot until the first provision.
 *
 * Main loop:
 *   - While unprovisioned, poll BLE and run the deferred Wi-Fi join or
 *     hotspot start. This is the first provisioning: main_app connects,
 *     stores the result, and lights the provision LEDs.
 *   - On success, restart app_bin and stop BLE once the phone disconnects
 *     or ~600ms after the GATT result is queued so the AIC8800DC radio
 *     is dedicated to Wi-Fi. The provision LED stays under main_app.
 *   - While app_bin is running, poll leftover BLE commands until BLE
 *     stops, guard against stray bluetoothd processes, and restart
 *     app_bin with backoff if it exits.
 *   - A long press on recovery or a BLE provision reset clears
 *     provisioning, stops app_bin, tears Wi-Fi down back to idle
 *     managed mode, and restarts BLE advertising so the combo radio is
 *     not shared between BLE and a live Wi-Fi link.
 *
 * app_bin is not started by an init script. main_app launches it.
 */
#include "ble/ble.h"
#include "ble_button.h"
#include "ble_config.h"
#include "ble_provision.h"
#include "ble_wifi.h"
#include "led/ble_led.h"
#include "libs/log/log.h"
#include "libs/time/time_util.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * Combo-chip coexistence: stop BLE ~600ms after the GATT success response
 * was queued to bluetoothd (~15-40 BLE connection events — ample for the
 * single notify PDU to be LL-ACKed), or immediately once the phone drops
 * the BLE link. A live bluetoothd stalls the shared Wi-Fi radio (AP
 * beacons and 4-way WPA2 handshakes included).
 */
#define BLE_SHUTDOWN_AFTER_ACK_US  (500ULL * 1000ULL)
#define BLE_SHUTDOWN_FALLBACK_US   (3000ULL * 1000ULL)

#define APP_BACKOFF_MIN_SEC  1
#define APP_BACKOFF_MAX_SEC  30
#define APP_STABLE_SEC       60
#define APP_CRASH_LIMIT      5
#define APP_CRASH_WINDOW_SEC 60

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int signo)
{
	(void)signo;
	g_running = 0;
}

/* ── default app process management ──────────────────────────────── */

static const char *app_basename_from_path(const char *path)
{
	const char *name;

	if (!path || path[0] == '\0')
		return "net_app";

	name = strrchr(path, '/');
	return (name && name[1] != '\0') ? name + 1 : path;
}

static pid_t g_app_pid;
static int g_app_manage;
static int g_app_stop_requested;
static int g_app_give_up;
static int g_app_stable;
static int g_app_backoff_sec = APP_BACKOFF_MIN_SEC;
static int g_app_crash_count;
static time_t g_app_started_at;
static time_t g_app_restart_at;
static time_t g_app_crash_window_start;

static time_t mono_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

static const char *managed_app_bin(void)
{
	if (g_ble_config.settings.app_bin[0] == '\0')
		return BLE_APP_BIN_DEFAULT;
	return g_ble_config.settings.app_bin;
}

static void stop_app(void)
{
	int status;
	int i;

	if (g_app_pid <= 0)
		return;

	g_app_stop_requested = 1;
	if (kill(g_app_pid, SIGTERM) != 0 && errno == ESRCH) {
		waitpid(g_app_pid, &status, WNOHANG);
		g_app_pid = 0;
		g_app_stop_requested = 0;
		return;
	}

	for (i = 0; i < 40; i++) {
		if (waitpid(g_app_pid, &status, WNOHANG) == g_app_pid) {
			g_app_pid = 0;
			g_app_stop_requested = 0;
			return;
		}
		usleep(50 * 1000);
	}

	kill(g_app_pid, SIGKILL);
	waitpid(g_app_pid, &status, 0);
	g_app_pid = 0;
	g_app_stop_requested = 0;
}

/*
 * Network-reset paths only: request app_bin shutdown (SIGTERM) and
 * return immediately — never block and never SIGKILL. The app may be
 * in the middle of claiming USB endpoints, and a hard kill there
 * leaves the endpoints unavailable to the next launch. The child is
 * reaped lazily by the stop_app() inside the next launch_app().
 */
static void request_app_stop(void)
{
	int status;

	if (g_app_pid <= 0)
		return;

	g_app_stop_requested = 1;
	LOGI("main_app: requesting %s shutdown pid=%d (SIGTERM, no wait)",
	     app_basename_from_path(managed_app_bin()), (int)g_app_pid);
	if (kill(g_app_pid, SIGTERM) != 0 && errno == ESRCH) {
		waitpid(g_app_pid, &status, WNOHANG);
		g_app_pid = 0;
		g_app_stop_requested = 0;
	}
}

static int spawn_app(void)
{
	const char *bin = managed_app_bin();
	const char *app_name = app_basename_from_path(bin);
	pid_t pid;

	if (access(bin, X_OK) != 0) {
		LOGE("main_app: cannot execute %s (%s), stop restarting",
		     bin, strerror(errno));
		g_app_give_up = 1;
		return -1;
	}

	pid = fork();
	if (pid < 0) {
		LOGE("main_app: fork %s failed: %s", app_name, strerror(errno));
		return -1;
	}
	if (pid == 0) {
		signal(SIGINT, SIG_DFL);
		signal(SIGTERM, SIG_DFL);
		execl(bin, app_name, (char *)NULL);
		_exit(127);
	}

	g_app_pid = pid;
	g_app_started_at = mono_sec();
	g_app_stable = 0;
	g_app_stop_requested = 0;
	g_app_restart_at = 0;
	LOGI("main_app: launched %s (%s) pid=%d", app_name, bin, (int)pid);
	return 0;
}

/* Intentional start/restart: stop the known child and launch immediately. */
static void launch_app(void)
{
	const char *bin = managed_app_bin();

	if (g_app_pid > 0)
		LOGI("main_app: restarting %s", app_basename_from_path(bin));
	stop_app();
	g_app_manage = 1;
	g_app_give_up = 0;
	g_app_backoff_sec = APP_BACKOFF_MIN_SEC;
	g_app_crash_count = 0;
	g_app_crash_window_start = 0;
	g_app_restart_at = 0;
	(void)spawn_app();
}

static void note_app_exit(int status)
{
	const char *app_name = app_basename_from_path(managed_app_bin());
	time_t now = mono_sec();

	if (WIFSIGNALED(status)) {
		LOGW("main_app: %s pid exited signal=%d", app_name,
		     WTERMSIG(status));
	} else {
		LOGW("main_app: %s pid exited status=%d", app_name,
		     WIFEXITED(status) ? WEXITSTATUS(status) : status);
	}

	if (g_app_crash_window_start == 0 ||
	    now - g_app_crash_window_start > APP_CRASH_WINDOW_SEC) {
		g_app_crash_window_start = now;
		g_app_crash_count = 1;
	} else {
		g_app_crash_count++;
	}

	if (g_app_crash_count > APP_CRASH_LIMIT) {
		LOGE("main_app: %s exited %d times in %ds, stop restarting",
		     app_name, g_app_crash_count, APP_CRASH_WINDOW_SEC);
		g_app_give_up = 1;
		return;
	}

	g_app_restart_at = now + g_app_backoff_sec;
	LOGW("main_app: restart %s in %ds", app_name, g_app_backoff_sec);
	if (g_app_backoff_sec < APP_BACKOFF_MAX_SEC) {
		g_app_backoff_sec *= 2;
		if (g_app_backoff_sec > APP_BACKOFF_MAX_SEC)
			g_app_backoff_sec = APP_BACKOFF_MAX_SEC;
	}
}

/* Called every main-loop turn (~10ms). */
static void supervise_app(void)
{
	int status;
	pid_t pid;
	time_t now;

	if (!g_app_manage)
		return;

	if (g_app_pid > 0) {
		pid = waitpid(g_app_pid, &status, WNOHANG);
		if (pid == 0) {
			if (!g_app_stable &&
			    mono_sec() - g_app_started_at >= APP_STABLE_SEC) {
				g_app_stable = 1;
				g_app_backoff_sec = APP_BACKOFF_MIN_SEC;
				g_app_crash_count = 0;
				g_app_crash_window_start = 0;
			}
			return;
		}
		if (pid == g_app_pid) {
			g_app_pid = 0;
			if (g_app_stop_requested) {
				g_app_stop_requested = 0;
				return;
			}
			note_app_exit(status);
			return;
		}
		return;
	}

	if (g_app_give_up)
		return;

	now = mono_sec();
	if (g_app_restart_at != 0 && now < g_app_restart_at)
		return;

	if (spawn_app() != 0 && !g_app_give_up) {
		g_app_restart_at = now + g_app_backoff_sec;
		if (g_app_backoff_sec < APP_BACKOFF_MAX_SEC) {
			g_app_backoff_sec *= 2;
			if (g_app_backoff_sec > APP_BACKOFF_MAX_SEC)
				g_app_backoff_sec = APP_BACKOFF_MAX_SEC;
		}
	}
}

/*
 * Take Wi-Fi completely down and return wlan0 to idle managed mode before
 * BLE advertising restarts.
 *   - Wait for hostapd / wpa_supplicant / udhcpc to actually exit so
 *     NL80211_CMD_STOP_AP finishes before BLE opens hci0 on the shared radio.
 *   - Switch wlan0 out of __ap back to managed while DOWN (do NOT touch p2p0),
 *     leaving the combo chip in the same idle state as an unprovisioned boot.
 *   - Only the AP dnsmasq is killed by PID; USB RNDIS dnsmasq keeps running.
 */
static void stop_wifi_radio(void)
{
	(void)system(
		"wpa_cli -i wlan0 terminate >/dev/null 2>&1; "
		"if [ -f /var/run/udhcpc.wlan0.pid ]; then "
		"kill \"$(cat /var/run/udhcpc.wlan0.pid)\" 2>/dev/null; "
		"rm -f /var/run/udhcpc.wlan0.pid; fi; "
		"if [ -f /var/run/parkia_cube_dnsmasq.pid ]; then "
		"kill \"$(cat /var/run/parkia_cube_dnsmasq.pid)\" "
		"2>/dev/null; rm -f /var/run/parkia_cube_dnsmasq.pid; fi; "
		"killall hostapd wpa_supplicant udhcpc 2>/dev/null; "
		"for _ in 1 2 3 4 5 6 7 8 9 10; do "
		"pidof hostapd wpa_supplicant udhcpc >/dev/null 2>&1 || break; "
		"usleep 100000 2>/dev/null || sleep 1; "
		"done; "
		"killall -9 hostapd wpa_supplicant udhcpc 2>/dev/null; "
		"rm -rf /var/run/hostapd /var/run/wpa_supplicant/wlan0 "
		"/tmp/wpa_supplicant.conf 2>/dev/null; "
		"ip addr flush dev wlan0 2>/dev/null; "
		"ip route flush dev wlan0 2>/dev/null; "
		"if iw dev wlan0 info 2>/dev/null | grep -q 'type AP\\|type __ap'; then "
		"ifconfig wlan0 down 2>/dev/null; "
		"iw dev wlan0 set type managed 2>/dev/null; "
		"ifconfig wlan0 up 2>/dev/null; "
		"fi");
}

static void enter_ble_listen(void)
{
	ble_led_init();
	ble_led_set_state(BLE_LED_WAIT_PROVISION);
}

static void restore_provisioned_network(void)
{
	char ssid[64];
	int rc;

	if (ble_config_is_ap_mode()) {
		if (g_ble_config.provision.hotspot_ssid[0]) {
			snprintf(ssid, sizeof(ssid), "%s",
				 g_ble_config.provision.hotspot_ssid);
		} else {
			ble_config_build_default_hotspot_ssid(
				ssid, sizeof(ssid), g_ble_config.hsi.serial_no);
		}
		LOGI("main_app: restoring AP ssid=%s", ssid);
		rc = ble_wifi_start_ap(ssid,
				       g_ble_config.provision.hotspot_password,
				       g_ble_config.provision.hotspot_channel);
		if (rc != 0)
			LOGW("main_app: AP restore failed");
		return;
	}

	if (!g_ble_config.provision.ssid[0]) {
		LOGW("main_app: provisioned STA has no ssid");
		return;
	}
	LOGI("main_app: restoring STA ssid=%s", g_ble_config.provision.ssid);
	rc = ble_wifi_connect(g_ble_config.provision.ssid,
			      g_ble_config.provision.password, NULL, 0);
	if (rc != 0)
		LOGW("main_app: STA restore failed");
}

/* ── main ───────────────────────────────────────────────────────── */

int main(void)
{
	signal(SIGINT, handle_signal);
	signal(SIGTERM, handle_signal);

	log_init();
	LOGI("%s %s starting (system entry point)",
	     BLE_APP_NAME, BLE_APP_VERSION);

	if (ble_config_init() != 0) {
		LOGE("ble_config_init failed");
		return 1;
	}

	ble_provision_init();
	ble_button_init();

	/*
	 * Keep the AIC8800DC awake. The default autosuspend timeout puts
	 * the combo chip to sleep and drops Wi-Fi. Apply it at startup,
	 * before the first STA join or hotspot start.
	 */
	(void)system(
		"for d in /sys/bus/usb/devices/[0-9]*/power; do "
		"echo on  > \"$d/control\"   2>/dev/null; "
		"echo -1  > \"$d/autosuspend\" 2>/dev/null; "
		"done");

	bool wifi_up = false;
	uint64_t ble_shutdown_at_us = 0;
	time_t last_coex_guard_sec = 0;
	bool provisioned = ble_config_is_ap_mode() ||
			   ble_config_is_provisioned();

	/*
	 * wlan0 is created by aic8800_fdrv, not by the USB gadget (usb0).
	 * Load it before BLE or a saved-network restore. Advertising uses
	 * the same combo firmware; without this interface the controller
	 * never comes up.
	 */
	if (ble_wifi_ensure_ready() != 0)
		LOGW("main_app: wlan0 not ready");

	if (provisioned) {
		/*
		 * S40bluetoothd starts bluetoothd on every boot (either
		 * immediately or via its 30s background hci0 waiter).
		 * Kill it before bringing up STA/AP so hci0 does not share
		 * the AIC8800DC radio with Wi-Fi.
		 */
		ble_stop();
		restore_provisioned_network();
		launch_app();
		wifi_up = true;
		LOGI("main_app: already provisioned, BLE stopped");
	} else {
		launch_app();
		LOGI("main_app: not provisioned, waiting for BLE config");
		enter_ble_listen();
		ble_init();
		LOGI("main_app: BLE started");
	}

	/*
	 * Main loop: drive the first provision, then watch app_bin.
	 */
	while (g_running) {
		if (!wifi_up) {
			ble_poll();
		} else {
			ble_poll_commands();
		}

		ble_provision_poll();

		if (ble_button_poll()) {
			LOGI("main_app: factory reset triggered by button");
			/*
			 * Combo chip shares 2.4GHz between BLE and Wi-Fi.
			 * Stop app_bin first (so its wireless watchdog does
			 * not fight over wlan0 or the LED), tear Wi-Fi down
			 * cleanly back to idle managed mode, then restart BLE.
			 */
			ble_shutdown_at_us = 0;
			g_app_manage = 0;
			request_app_stop();
			stop_wifi_radio();
			wifi_up = false;
			enter_ble_listen();
			ble_restart();
		}

		if (ble_provision_should_restart_app()) {
			ble_led_set_state(BLE_LED_ONLINE);
			launch_app();
			wifi_up = true;

			if (ble_daemon_alive() || ble_is_running()) {
				ble_shutdown_at_us = time_mono_us() +
						     BLE_SHUTDOWN_FALLBACK_US;
				LOGI("main_app: provisioned, app restarted; BLE stop "
				     "%llums after ack, fallback %llums (combo chip coex)",
				     (unsigned long long)(BLE_SHUTDOWN_AFTER_ACK_US / 1000ULL),
				     (unsigned long long)(BLE_SHUTDOWN_FALLBACK_US / 1000ULL));
			} else {
				ble_shutdown_at_us = 0;
				LOGI("main_app: provisioned (AP), app restarted; BLE already stopped");
			}
		}

		/*
		 * Deferred BLE shutdown: the combo chip shares one radio
		 * between BT and Wi-Fi. Keeping bluetoothd alive stalls the
		 * Wi-Fi data plane and starves AP beacons / 4-way handshakes.
		 * Stop BLE as soon as the phone disconnects after the ack, or
		 * 600ms after the ack was queued (whichever comes first).
		 */
		if (ble_shutdown_at_us) {
			uint64_t now_us = time_mono_us();
			uint64_t ack_at_us = ble_prov_success_sent_at_us();
			bool due = now_us >= ble_shutdown_at_us;

			if (ack_at_us) {
				if (!ble_has_connected_central() ||
				    now_us >= ack_at_us + BLE_SHUTDOWN_AFTER_ACK_US)
					due = true;
			}
			if (due) {
				ble_shutdown_at_us = 0;
				ble_stop();
				LOGI("main_app: BLE stopped (combo chip coex)%s",
				     ack_at_us ? "" : " [fallback, ack not sent]");
			}
		} else if (wifi_up) {
			/*
			 * Guard against S40bluetoothd's 30s background hci0
			 * boot waiter spawning bluetoothd after main_app has
			 * already entered provisioned Wi-Fi mode.
			 */
			time_t now_sec = time_mono_sec();

			if (now_sec != last_coex_guard_sec) {
				last_coex_guard_sec = now_sec;
				if (ble_daemon_alive()) {
					LOGW("main_app: stray bluetoothd detected while Wi-Fi active, stopping");
					ble_stop();
				}
			}
		}

		/*
		 * BLE reset_provision clears the saved config. Stop app_bin
		 * and tear Wi-Fi down before BLE advertising restarts — same
		 * combo-chip coexistence reason as the button path.
		 */
		if (wifi_up && !ble_config_is_provisioned() &&
		    !ble_config_is_ap_mode()) {
			wifi_up = false;
			ble_shutdown_at_us = 0;
			g_app_manage = 0;
			request_app_stop();
			stop_wifi_radio();
			enter_ble_listen();
			ble_restart();
			LOGI("main_app: device reset to unprovisioned, "
			     "Wi-Fi down, BLE advertising restarted");
		}

		supervise_app();
		usleep(10 * 1000);
	}

	stop_app();
	ble_led_deinit();
	LOGI("%s stopping", BLE_APP_NAME);
	log_close();
	return 0;
}

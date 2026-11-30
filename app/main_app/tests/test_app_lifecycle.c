#define MAIN_APP_UNIT_TEST 1
#define APP_STOP_WAIT_MS   200U
#define APP_KILL_WAIT_MS   1000U

#include "../main.c"

#include <assert.h>
#include <sys/stat.h>

/* Minimal stubs for unused BLE / Wi-Fi / log symbols referenced in main.c. */
ble_app_config_t g_ble_config;

void log_write(log_level_t level, const char *file, const char *func,
	       int line, const char *fmt, ...)
{
	(void)level;
	(void)file;
	(void)func;
	(void)line;
	(void)fmt;
}

int ble_led_init(void) { return 0; }
int ble_led_set_state(ble_led_state_t state) { (void)state; return 0; }
bool ble_config_is_ap_mode(void) { return false; }
void ble_config_build_default_hotspot_ssid(char *buf, size_t size,
					   const char *serial_no)
{
	(void)serial_no;
	if (buf && size > 0)
		buf[0] = '\0';
}
int ble_wifi_start_ap(const char *ssid, const char *psk, int channel)
{
	(void)ssid;
	(void)psk;
	(void)channel;
	return 0;
}
int ble_wifi_connect(const char *ssid, const char *psk, char *ip_out,
		     size_t ip_out_len)
{
	(void)ssid;
	(void)psk;
	(void)ip_out;
	(void)ip_out_len;
	return 0;
}

static void copy_self_as(const char *dst_path)
{
	char self_path[PATH_MAX];
	char buf[8192];
	ssize_t len;
	int in_fd;
	int out_fd;

	len = readlink("/proc/self/exe", self_path, sizeof(self_path) - 1);
	assert(len > 0);
	self_path[len] = '\0';

	in_fd = open(self_path, O_RDONLY);
	assert(in_fd >= 0);
	unlink(dst_path);
	out_fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
	assert(out_fd >= 0);

	while ((len = read(in_fd, buf, sizeof(buf))) > 0) {
		ssize_t off = 0;

		while (off < len) {
			ssize_t w = write(out_fd, buf + off, (size_t)(len - off));

			assert(w > 0);
			off += w;
		}
	}
	assert(len == 0);
	close(in_fd);
	close(out_fd);
	assert(chmod(dst_path, 0755) == 0);
}

static void test_stop_app_clean_exit(const char *bin)
{
	snprintf(g_ble_config.settings.app_bin,
		 sizeof(g_ble_config.settings.app_bin), "%s", bin);

	g_app_pid = 0;
	g_app_manage = 0;
	g_app_stop_requested = 0;
	assert(spawn_app() == 0);
	assert(g_app_pid > 0);
	usleep(50 * 1000);

	stop_app();
	assert(g_app_pid == 0);
	assert(g_app_stop_requested == 0);
}

static void test_stop_app_never_sends_sigkill_and_spawn_kills_lingering(
	const char *bin, const char *mcp_bin)
{
	pid_t child_ign;
	pid_t stray_pid;
	pid_t mcp_pid;
	int status = 0;

	snprintf(g_ble_config.settings.app_bin,
		 sizeof(g_ble_config.settings.app_bin), "%s", bin);

	/* 1. Spawn a child that ignores SIGTERM; stop_app() must NOT SIGKILL it. */
	{
		int ready_pipe[2];
		char byte = 0;

		assert(pipe(ready_pipe) == 0);
		child_ign = fork();
		assert(child_ign >= 0);
		if (child_ign == 0) {
			close(ready_pipe[0]);
			signal(SIGTERM, SIG_IGN);
			assert(write(ready_pipe[1], "1", 1) == 1);
			close(ready_pipe[1]);
			for (;;)
				pause();
		}
		close(ready_pipe[1]);
		assert(read(ready_pipe[0], &byte, 1) == 1);
		close(ready_pipe[0]);
	}
	g_app_pid = child_ign;
	g_app_manage = 0;
	g_app_stop_requested = 0;

	stop_app();
	assert(g_app_pid == child_ign);
	assert(g_app_stop_requested == 1);
	assert(kill(child_ign, 0) == 0);
	assert(!proc_is_zombie(child_ign));

	/* 2. Spawn an unrelated stray process with the same basename AND a
	 * prefix-similar decoy process (parkia_ut_net_app_mcp). */
	stray_pid = fork();
	assert(stray_pid >= 0);
	if (stray_pid == 0) {
		execl(bin, "parkia_ut_net_app", (char *)NULL);
		_exit(127);
	}
	mcp_pid = fork();
	assert(mcp_pid >= 0);
	if (mcp_pid == 0) {
		execl(mcp_bin, "parkia_ut_net_app_mcp", (char *)NULL);
		_exit(127);
	}
	usleep(80 * 1000);
	assert(proc_matches_app_name(stray_pid, "parkia_ut_net_app") == 1);
	assert(proc_matches_app_name(mcp_pid, "parkia_ut_net_app") == 0);

	/* 3. spawn_app() must SIGKILL both the lingering g_app_pid and stray_pid,
	 * leave mcp_pid untouched, and launch a fresh replacement. */
	assert(spawn_app() == 0);
	assert(g_app_pid > 0 && g_app_pid != child_ign && g_app_pid != stray_pid);
	assert(kill(child_ign, 0) != 0 && errno == ESRCH);
	assert(waitpid(stray_pid, &status, 0) == stray_pid);
	assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
	assert(kill(mcp_pid, 0) == 0 && !proc_is_zombie(mcp_pid));

	/* Cleanup launched app and decoy process. */
	stop_app();
	assert(g_app_pid == 0);
	kill(mcp_pid, SIGKILL);
	waitpid(mcp_pid, &status, 0);
}

static void test_supervise_reaps_late_exiting_child(void)
{
	int ready_pipe[2];
	char byte = 0;
	pid_t child;

	assert(pipe(ready_pipe) == 0);
	child = fork();
	assert(child >= 0);
	if (child == 0) {
		close(ready_pipe[0]);
		signal(SIGTERM, SIG_IGN);
		assert(write(ready_pipe[1], "1", 1) == 1);
		close(ready_pipe[1]);
		usleep(350 * 1000);
		_exit(0);
	}
	close(ready_pipe[1]);
	assert(read(ready_pipe[0], &byte, 1) == 1);
	close(ready_pipe[0]);
	g_app_pid = child;
	g_app_manage = 0;
	g_app_stop_requested = 0;

	/* stop_app() times out at 200ms without SIGKILL. */
	stop_app();
	assert(g_app_pid == child);
	assert(g_app_stop_requested == 1);

	/* Once child exits on its own, supervise_app() reaps it even when
	 * g_app_manage == 0 so it never becomes a zombie. */
	usleep(250 * 1000);
	supervise_app();
	assert(g_app_pid == 0);
	assert(g_app_stop_requested == 0);
}

int main(int argc, char **argv)
{
	const char *self = (argc > 0 && argv[0]) ? app_basename_from_path(argv[0]) : "";
	const char *bin = "/tmp/parkia_ut_net_app";
	const char *mcp_bin = "/tmp/parkia_ut_net_app_mcp";

	/* Helper child mode when exec'd as the dummy target or decoy binary. */
	if (strcmp(self, "parkia_ut_net_app") == 0 ||
	    strcmp(self, "parkia_ut_net_app_mcp") == 0) {
		for (;;)
			pause();
	}

	copy_self_as(bin);
	copy_self_as(mcp_bin);

	test_stop_app_clean_exit(bin);
	test_stop_app_never_sends_sigkill_and_spawn_kills_lingering(bin, mcp_bin);
	test_supervise_reaps_late_exiting_child();

	unlink(bin);
	unlink(mcp_bin);
	printf("main_app lifecycle: ok\n");
	return 0;
}

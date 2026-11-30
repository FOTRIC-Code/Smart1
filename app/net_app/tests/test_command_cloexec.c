#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "../rtp/rtp_server.c"
#include "platform/command.h"

#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

void log_write(log_level_t level, const char *file, const char *func,
	       int line, const char *fmt, ...)
{
	(void)level;
	(void)file;
	(void)func;
	(void)line;
	(void)fmt;
}

int rtp_wire_encode_alarm_frame(const alarm_event_t *event, uint16_t sequence,
				uint8_t *out, size_t out_size,
				size_t *out_len)
{
	(void)event;
	(void)sequence;
	(void)out;
	(void)out_size;
	(void)out_len;
	return -1;
}

static int pick_free_tcp_port(void)
{
	struct sockaddr_in addr;
	socklen_t len = sizeof(addr);
	int fd = socket(AF_INET, SOCK_STREAM, 0);

	assert(fd >= 0);
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = 0;
	assert(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
	assert(getsockname(fd, (struct sockaddr *)&addr, &len) == 0);
	close(fd);
	return ntohs(addr.sin_port);
}

static int open_leaked_listen_socket(int *port_out)
{
	struct sockaddr_in addr;
	socklen_t len = sizeof(addr);
	int fd = socket(AF_INET, SOCK_STREAM, 0);

	assert(fd >= 0);
	assert((fcntl(fd, F_GETFD, 0) & FD_CLOEXEC) == 0);

	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = 0;
	assert(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
	assert(listen(fd, 4) == 0);
	assert(getsockname(fd, (struct sockaddr *)&addr, &len) == 0);
	*port_out = ntohs(addr.sin_port);
	return fd;
}

static int can_bind_tcp_port(int port)
{
	struct sockaddr_in addr;
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	int rc;

	assert(fd >= 0);
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons((uint16_t)port);
	rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
	close(fd);
	return rc == 0;
}

static pid_t read_pid_from_file(const char *path)
{
	FILE *fp;
	long pid = 0;

	fp = fopen(path, "r");
	assert(fp != NULL);
	assert(fscanf(fp, "%ld", &pid) == 1);
	fclose(fp);
	assert(pid > 1);
	return (pid_t)pid;
}

static void kill_bg_pid(pid_t pid)
{
	if (pid > 1)
		kill(pid, SIGKILL);
}

static void test_rtp_server_cloexec(void)
{
	char pidfile[64];
	char cmd[256];
	struct sockaddr_in addr;
	int port = pick_free_tcp_port();
	int cli;
	int tries;
	int accepted_fd = -1;
	pid_t bg_pid;

	assert(rtp_server_start(port) == 0);
	assert(s_listen_fd >= 0);
	assert((fcntl(s_listen_fd, F_GETFD, 0) & FD_CLOEXEC) != 0);

	cli = socket(AF_INET, SOCK_STREAM, 0);
	assert(cli >= 0);
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = htons((uint16_t)port);
	assert(connect(cli, (struct sockaddr *)&addr, sizeof(addr)) == 0);

	for (tries = 0; tries < 50; tries++) {
		pthread_mutex_lock(&s_lock);
		if (s_clients[0].active)
			accepted_fd = s_clients[0].fd;
		pthread_mutex_unlock(&s_lock);
		if (accepted_fd >= 0)
			break;
		usleep(10 * 1000);
	}
	assert(accepted_fd >= 0);
	assert((fcntl(accepted_fd, F_GETFD, 0) & FD_CLOEXEC) != 0);
	close(cli);

	/* Even raw system() must not inherit the RTP listen socket. */
	snprintf(pidfile, sizeof(pidfile), "/tmp/test_rtp_cloexec_%ld.pid",
		 (long)getpid());
	snprintf(cmd, sizeof(cmd),
		 "sleep 30 >/dev/null 2>&1 & echo $! > %s", pidfile);
	assert(system(cmd) == 0);
	bg_pid = read_pid_from_file(pidfile);
	unlink(pidfile);
	assert(kill(bg_pid, 0) == 0);

	rtp_server_stop();
	assert(can_bind_tcp_port(port));
	assert(rtp_server_start(port) == 0);
	rtp_server_stop();

	kill_bg_pid(bg_pid);
}

static void test_net_run_command_closes_leaked_fds(void)
{
	char pidfile[64];
	char cmd[256];
	int port = 0;
	int leaked_fd = open_leaked_listen_socket(&port);
	pid_t bg_pid;

	snprintf(pidfile, sizeof(pidfile), "/tmp/test_cmd_cloexec_%ld.pid",
		 (long)getpid());
	snprintf(cmd, sizeof(cmd),
		 "sleep 30 >/dev/null 2>&1 & echo $! > %s", pidfile);
	assert(net_run_command(cmd) == 0);

	bg_pid = read_pid_from_file(pidfile);
	unlink(pidfile);
	assert(kill(bg_pid, 0) == 0);

	/* Closing the parent fd must immediately free the listening port. */
	close(leaked_fd);
	assert(can_bind_tcp_port(port));

	kill_bg_pid(bg_pid);

	assert(net_run_command("exit 0") == 0);
	assert(net_run_command("exit 42") == 42);
	assert(net_run_command("") == -1);
	assert(net_run_command(NULL) == -1);
}

static void test_net_read_command_output_closes_leaked_fds(void)
{
	char cmd[256];
	char out[64];
	int port = 0;
	int leaked_fd = open_leaked_listen_socket(&port);

	snprintf(cmd, sizeof(cmd),
		 "if [ -e /proc/$$/fd/%d ]; then echo LEAKED; else echo CLEAN; fi",
		 leaked_fd);
	assert(net_read_command_output(cmd, out, sizeof(out)) == 0);
	assert(strcmp(out, "CLEAN\n") == 0);

	close(leaked_fd);
	assert(can_bind_tcp_port(port));

	assert(net_read_command_output("printf 'hello'; exit 7", out,
				       sizeof(out)) == 7);
	assert(strcmp(out, "hello") == 0);

	assert(net_read_command_output("printf 'abcdef'", out, 4) == 0);
	assert(strcmp(out, "abc") == 0);

	assert(net_read_command_output(NULL, out, sizeof(out)) == -1);
	assert(net_read_command_output("echo ok", NULL, sizeof(out)) == -1);
	assert(net_read_command_output("echo ok", out, 0) == -1);
}

int main(void)
{
	test_rtp_server_cloexec();
	test_net_run_command_closes_leaked_fds();
	test_net_read_command_output_closes_leaked_fds();
	printf("command cloexec and rtp_server fd leak tests: ok\n");
	return 0;
}

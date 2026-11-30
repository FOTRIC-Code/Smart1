#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "platform/command.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int inherited_fd_limit(void)
{
	struct rlimit rl;
	long limit = 0;

	if (getrlimit(RLIMIT_NOFILE, &rl) == 0 &&
	    rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur > 0) {
		limit = (long)rl.rlim_cur;
	} else {
		limit = sysconf(_SC_OPEN_MAX);
	}
	if (limit <= 0)
		limit = 1024;
	if (limit > 65536)
		limit = 65536;
	return (int)limit;
}

static void close_inherited_fds(int max_fd)
{
	int fd;

#ifdef SYS_close_range
	if (syscall(SYS_close_range, 3U, ~0U, 0U) == 0)
		return;
#endif
	for (fd = 3; fd < max_fd; fd++)
		close(fd);
}

static int wait_child_exit(pid_t pid)
{
	int status = 0;

	while (waitpid(pid, &status, 0) < 0) {
		if (errno == EINTR)
			continue;
		return -1;
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);

	return -1;
}

static int create_cloexec_pipe(int fds[2])
{
#if defined(__linux__) && defined(O_CLOEXEC)
	if (pipe2(fds, O_CLOEXEC) == 0)
		return 0;
	if (errno != ENOSYS)
		return -1;
#endif
	if (pipe(fds) != 0)
		return -1;
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	fcntl(fds[1], F_SETFD, FD_CLOEXEC);
	return 0;
}

int net_run_command(const char *command)
{
	int max_fd;
	pid_t pid;

	if (!command || command[0] == '\0')
		return -1;

	max_fd = inherited_fd_limit();
	pid = fork();
	if (pid < 0)
		return -1;

	if (pid == 0) {
		close_inherited_fds(max_fd);
		execl("/bin/sh", "sh", "-c", command, (char *)NULL);
		_exit(127);
	}

	return wait_child_exit(pid);
}

int net_read_command_output(const char *command, char *buffer,
			      size_t buffer_size)
{
	int fds[2];
	int max_fd;
	pid_t pid;
	size_t used = 0;

	if (!command || !buffer || buffer_size == 0)
		return -1;

	buffer[0] = '\0';
	if (create_cloexec_pipe(fds) != 0)
		return -1;

	max_fd = inherited_fd_limit();
	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}

	if (pid == 0) {
		close(fds[0]);
		if (fds[1] != STDOUT_FILENO) {
			if (dup2(fds[1], STDOUT_FILENO) < 0)
				_exit(127);
		} else {
			int flags = fcntl(STDOUT_FILENO, F_GETFD, 0);

			if (flags >= 0)
				fcntl(STDOUT_FILENO, F_SETFD,
				      flags & ~FD_CLOEXEC);
		}
		close_inherited_fds(max_fd);
		execl("/bin/sh", "sh", "-c", command, (char *)NULL);
		_exit(127);
	}

	close(fds[1]);
	while (used + 1 < buffer_size) {
		ssize_t n = read(fds[0], buffer + used,
				 buffer_size - used - 1);

		if (n > 0) {
			used += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		break;
	}

	buffer[used] = '\0';
	close(fds[0]);
	return wait_child_exit(pid);
}

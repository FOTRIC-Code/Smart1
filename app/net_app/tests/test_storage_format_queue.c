#include "net_common/net_common.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static void *wait_idle(void *arg)
{
	int *result = arg;

	*result = net_storage_gate(NET_STORAGE_GATE_WAIT, 2000);
	return NULL;
}

int main(void)
{
	pthread_t thread;
	int waited = 1;

	assert(net_storage_gate(NET_STORAGE_GATE_GET, 0) == NET_STORAGE_GATE_IDLE);
	assert(net_storage_gate(NET_STORAGE_GATE_WAIT, 50) == 0);

	assert(net_storage_gate(NET_STORAGE_GATE_CLAIM, 0) == 0);
	assert(net_storage_gate(NET_STORAGE_GATE_WAIT, 80) == -1);
	net_storage_gate(NET_STORAGE_GATE_BEGIN, 0);
	assert(net_storage_gate(NET_STORAGE_GATE_GET, 0) == NET_STORAGE_GATE_FORMAT);
	assert(net_storage_gate(NET_STORAGE_GATE_CLAIM, 0) == -1);
	assert(pthread_create(&thread, NULL, wait_idle, &waited) == 0);
	usleep(50 * 1000);
	assert(waited == 1);
	net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);
	assert(pthread_join(thread, NULL) == 0);
	assert(waited == 0);

	assert(net_storage_gate(NET_STORAGE_GATE_CLAIM, 0) == -1);
	assert(net_storage_gate(NET_STORAGE_GATE_WAIT, 50) == 0);
	net_storage_gate(NET_STORAGE_GATE_END, 0);
	assert(net_storage_gate(NET_STORAGE_GATE_GET, 0) == NET_STORAGE_GATE_IDLE);
	assert(net_storage_gate(NET_STORAGE_GATE_CLAIM, 0) == 0);
	net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);
	net_storage_gate(NET_STORAGE_GATE_RELEASE, 0);
	assert(net_storage_gate(NET_STORAGE_GATE_WAIT, 50) == 0);

	printf("storage format queue: ok\n");
	return 0;
}

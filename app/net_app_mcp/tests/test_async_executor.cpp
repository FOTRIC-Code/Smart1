#include "platform/async_executor.h"

#include <assert.h>
#include <stdio.h>

#include <chrono>
#include <condition_variable>
#include <mutex>

static void scenario(int number, bool condition)
{
	if (!condition)
		fprintf(stderr, "scenario %d failed\n", number);
	assert(condition);
}

int main()
{
	std::mutex mutex;
	std::condition_variable changed;
	bool first_started = false;
	bool release_first = false;
	int completed = 0;
	AsyncExecutor executor(1, 1);

	scenario(1, executor.submit([&] {
		std::unique_lock<std::mutex> lock(mutex);
		first_started = true;
		changed.notify_all();
		changed.wait(lock, [&] { return release_first; });
		++completed;
		changed.notify_all();
	}));
	{
		std::unique_lock<std::mutex> lock(mutex);
		scenario(2, changed.wait_for(lock, std::chrono::seconds(2),
					    [&] { return first_started; }));
	}
	scenario(3, executor.depth() == 0);
	scenario(4, executor.submit([&] {
		std::lock_guard<std::mutex> lock(mutex);
		++completed;
		changed.notify_all();
	}));
	scenario(5, !executor.submit([] {}));
	scenario(6, executor.depth() == 1);
	{
		std::lock_guard<std::mutex> lock(mutex);
		release_first = true;
		changed.notify_all();
	}
	{
		std::unique_lock<std::mutex> lock(mutex);
		scenario(7, changed.wait_for(lock, std::chrono::seconds(2),
					    [&] { return completed == 2; }));
	}
	scenario(8, executor.depth() == 0);
	executor.stop();
	scenario(9, !executor.submit([] {}));
	executor.stop();
	printf("async executor scenarios passed\n");
	return 0;
}

#ifndef NET_APP_MCP_ASYNC_EXECUTOR_H
#define NET_APP_MCP_ASYNC_EXECUTOR_H

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class AsyncExecutor {
public:
	using Job = std::function<void()>;

	AsyncExecutor(size_t worker_count, size_t capacity);
	~AsyncExecutor();
	AsyncExecutor(const AsyncExecutor &) = delete;
	AsyncExecutor &operator=(const AsyncExecutor &) = delete;

	bool submit(Job job);
	void stop();
	size_t depth() const;

private:
	void worker();

	size_t capacity_;
	bool stopping_ = false;
	std::deque<Job> jobs_;
	std::vector<std::thread> workers_;
	mutable std::mutex mutex_;
	std::condition_variable ready_;
};

#endif

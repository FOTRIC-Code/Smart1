#include "platform/async_executor.h"

#include <stdexcept>

AsyncExecutor::AsyncExecutor(size_t worker_count, size_t capacity)
	: capacity_(capacity)
{
	if (worker_count == 0 || capacity == 0)
		throw std::invalid_argument("worker_count and capacity must be positive");
	for (size_t i = 0; i < worker_count; ++i)
		workers_.emplace_back(&AsyncExecutor::worker, this);
}

AsyncExecutor::~AsyncExecutor()
{
	stop();
}

bool AsyncExecutor::submit(Job job)
{
	if (!job)
		return false;
	std::lock_guard<std::mutex> lock(mutex_);
	if (stopping_ || jobs_.size() >= capacity_)
		return false;
	jobs_.push_back(std::move(job));
	ready_.notify_one();
	return true;
}

void AsyncExecutor::stop()
{
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (stopping_)
			return;
		stopping_ = true;
		jobs_.clear();
	}
	ready_.notify_all();
	for (std::thread &worker_thread : workers_) {
		if (worker_thread.joinable())
			worker_thread.join();
	}
}

size_t AsyncExecutor::depth() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return jobs_.size();
}

void AsyncExecutor::worker()
{
	while (true) {
		Job job;
		{
			std::unique_lock<std::mutex> lock(mutex_);
			ready_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
			if (stopping_)
				return;
			job = std::move(jobs_.front());
			jobs_.pop_front();
		}
		try {
			job();
		} catch (...) {
		}
	}
}

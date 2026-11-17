//
// Created by Yi Lu on 7/14/18.
//

#pragma once

#include <atomic>
#include <ostream>
#include <pthread.h>

namespace star
{
class SpinLock {
    public:
#if defined(TIGON_USE_PTHREAD_MUTEX)
	SpinLock()
	{
		pthread_mutex_init(&mutex_, nullptr);
	}
	~SpinLock()
	{
		pthread_mutex_destroy(&mutex_);
	}

	SpinLock(const SpinLock &) = delete;
	SpinLock &operator=(const SpinLock &) = delete;

	void lock()
	{
		pthread_mutex_lock(&mutex_);
	}

	void unlock()
	{
		pthread_mutex_unlock(&mutex_);
	}

    private:
	pthread_mutex_t mutex_;
#else
	// constructors
	SpinLock() = default;

	SpinLock(const SpinLock &) = delete; // non construction-copyable
	SpinLock &operator=(const SpinLock &) = delete; // non copyable

	// Modifiers
	void lock()
	{
		while (lock_.test_and_set(std::memory_order_acquire))
			;
	}

	void unlock()
	{
		lock_.clear(std::memory_order_release);
	}

	// friend declaration
	friend std::ostream &operator<<(std::ostream &, const SpinLock &);

    private:
	std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
#endif
};
} // namespace star

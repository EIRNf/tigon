//
// Created by Yi Lu on 7/14/18.
//

#pragma once

#include <atomic>
#include <ostream>
#include <pthread.h>

#if defined(TIGON_USE_PTHREAD_MUTEX)
#include "common/tigon_lock_sites.h"
#endif

namespace star
{
class SpinLock {
    public:
#if defined(TIGON_USE_PTHREAD_MUTEX)
	// mutex_benchmark: part of the latch site (common/tigon_lock_sites.h).
	// On, a pthread mutex registered with the preload shim; off, the
	// original spinlock. The layout is the same either way.
	SpinLock()
	{
		if (tigon_sites::latch()) {
			tigon_sites::mutex_init(&mutex_, "latch");
		}
	}
	~SpinLock()
	{
		if (tigon_sites::latch()) {
			pthread_mutex_destroy(&mutex_);
		}
	}

	SpinLock(const SpinLock &) = delete;
	SpinLock &operator=(const SpinLock &) = delete;

	// Contention counted as for the pthread latches (tigon_latch.h): try
	// first, and a held lock counts as contended before the usual wait.
	void lock()
	{
		tigon_sites::SiteCounters &c = tigon_sites::counters();
		tigon_sites::bump(c.latch_acquisitions);
		if (tigon_sites::latch()) {
			if (pthread_mutex_trylock(&mutex_) != 0) {
				tigon_sites::bump(c.latch_contended);
				pthread_mutex_lock(&mutex_);
			}
			return;
		}
		if (!lock_.test_and_set(std::memory_order_acquire)) {
			return;
		}
		tigon_sites::bump(c.latch_contended);
		while (lock_.test_and_set(std::memory_order_acquire))
			;
	}

	void unlock()
	{
		if (tigon_sites::latch()) {
			pthread_mutex_unlock(&mutex_);
			return;
		}
		lock_.clear(std::memory_order_release);
	}

	friend std::ostream &operator<<(std::ostream &, const SpinLock &);

    private:
	pthread_mutex_t mutex_;
	std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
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

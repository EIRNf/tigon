#pragma once

#include <pthread.h>

#if defined(TIGON_USE_PTHREAD_MUTEX)
// Tigon's pthread spinlocks, made replaceable (mutex_benchmark).
//
// glibc's pthread_spinlock_t is a 4-byte integer, too small for the preload
// shim (preload/pthread_lock_shim.cpp), which claims a mutex in place by
// writing a 16-byte header over it. So every pthread_spinlock_t becomes a
// pthread_mutex_t-sized latch, and pthread_spin_* go through the functions
// below, which pick at run time (TIGON_LOCK_SITES, see tigon_lock_sites.h):
//
//   latch site on:  a pthread mutex, registered with the shim as "latch".
//                   Always process-private, so that the shim, which skips
//                   PTHREAD_PROCESS_SHARED mutexes, claims it; a latch placed
//                   in CXL memory therefore only works within one process.
//   latch site off: the original pthread spinlock (in the first bytes),
//                   with the pshared value Tigon asked for.
//
// Both modes have the same layout, so turning the site on or off changes
// nothing else about the run.
//
// Contention is counted the same way in both modes (tigon_sites::counters):
// an acquisition tries the latch first, and one that finds it held counts
// as contended and then waits as before. The try is the same instruction the
// wait starts with (an exchange for the spinlock; for a mutex, glibc's
// compare-and-swap, or the shim's check of its owner), so the cost is one
// extra attempt, and only for a latch that is held.

#include "tigon_lock_sites.h"

static_assert(sizeof(pthread_spinlock_t) <= sizeof(pthread_mutex_t), "a spinlock must fit in a latch");

inline pthread_spinlock_t *tigon_latch_as_spin(pthread_mutex_t *latch)
{
	return reinterpret_cast<pthread_spinlock_t *>(latch);
}

inline int tigon_latch_init(pthread_mutex_t *latch, int pshared)
{
	if (tigon_sites::latch()) {
		return tigon_sites::mutex_init(latch, "latch");
	}
	return pthread_spin_init(tigon_latch_as_spin(latch), pshared);
}

// tigon_latch_init for a latch with storage next to it for its lock
// (`bytes` = tigon_sites::latch_storage(); see TwoPLMetadataInit).
inline int tigon_latch_init_at(pthread_mutex_t *latch, int pshared, void *storage, size_t bytes)
{
	if (tigon_sites::latch()) {
		return tigon_sites::mutex_init_at(latch, "latch", storage, bytes);
	}
	return pthread_spin_init(tigon_latch_as_spin(latch), pshared);
}

inline int tigon_latch_destroy(pthread_mutex_t *latch)
{
	if (tigon_sites::latch()) {
		return pthread_mutex_destroy(latch);
	}
	return pthread_spin_destroy(tigon_latch_as_spin(latch));
}

inline int tigon_latch_lock(pthread_mutex_t *latch)
{
	tigon_sites::SiteCounters &c = tigon_sites::counters();
	tigon_sites::bump(c.latch_acquisitions);
	if (tigon_sites::latch()) {
		if (pthread_mutex_trylock(latch) == 0) {
			return 0;
		}
		tigon_sites::bump(c.latch_contended);
		return pthread_mutex_lock(latch);
	}
	if (pthread_spin_trylock(tigon_latch_as_spin(latch)) == 0) {
		return 0;
	}
	tigon_sites::bump(c.latch_contended);
	return pthread_spin_lock(tigon_latch_as_spin(latch));
}

inline int tigon_latch_trylock(pthread_mutex_t *latch)
{
	int rc = tigon_sites::latch() ? pthread_mutex_trylock(latch) : pthread_spin_trylock(tigon_latch_as_spin(latch));
	if (rc == 0) {
		tigon_sites::bump(tigon_sites::counters().latch_acquisitions);
	}
	return rc;
}

inline int tigon_latch_unlock(pthread_mutex_t *latch)
{
	if (tigon_sites::latch()) {
		return pthread_mutex_unlock(latch);
	}
	return pthread_spin_unlock(tigon_latch_as_spin(latch));
}

// From here on, Tigon's spinlock code means the latch above.
#define pthread_spinlock_t pthread_mutex_t
#define pthread_spin_init(lock, pshared) tigon_latch_init((lock), (pshared))
#define pthread_spin_destroy(lock) tigon_latch_destroy((lock))
#define pthread_spin_lock(lock) tigon_latch_lock((lock))
#define pthread_spin_trylock(lock) tigon_latch_trylock((lock))
#define pthread_spin_unlock(lock) tigon_latch_unlock((lock))

#endif // TIGON_USE_PTHREAD_MUTEX

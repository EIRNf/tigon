#pragma once

// Tigon's lock-injection sites (mutex_benchmark). A site that is on uses a
// pthread mutex, which mutex_benchmark's preload shim
// (preload/pthread_lock_shim.cpp) can replace with one of its locks; a site
// that is off keeps Tigon's own synchronization, unchanged.
//
//   latch  every pthread spinlock (the per-record latches of TwoPL, Sundial
//          and the Pasha protocols, CCHashTable's buckets, the Pasha page
//          policies) and star::SpinLock (HashMap's stripes)
//   btree  the write latch of every B+-tree node (common/btree_olc); readers
//          stay optimistic, see NodeLock in BTreeOLC.h
//
// TIGON_LOCK_SITES chooses them when the process starts: a comma-separated
// list of site names, "none", or "all". Unset means "latch", which is what
// every build before the B+-tree site did. An unknown name stops the
// program, so a typo cannot silently run the wrong experiment.
//
// Each mutex a site creates is registered with the shim when the shim is
// preloaded (mutex_shim_register): the shim then claims it at once, outside
// the measured window when Tigon creates it while loading, and counts its
// use per site. Without the shim, registering does nothing.
//
// Contention counters (SiteCounters below) are kept at both sites whether
// they are on or off, so Tigon's own synchronization and an injected lock
// are measured the same way. The coordinator adds them up over the same
// seconds as the commits and prints one "site_stats:" line at the end.

#include <dlfcn.h>
#include <pthread.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace tigon_sites
{

enum : unsigned { kLatch = 1u, kBTree = 2u, kAll = kLatch | kBTree };

inline unsigned parse_sites(const char *text)
{
	if (text == nullptr) {
		return kLatch;
	}
	unsigned sites = 0;
	const char *p = text;
	while (*p != '\0') {
		const char *end = std::strchr(p, ',');
		size_t n = end != nullptr ? (size_t)(end - p) : std::strlen(p);
		if (n == 5 && std::strncmp(p, "latch", 5) == 0) {
			sites |= kLatch;
		} else if (n == 5 && std::strncmp(p, "btree", 5) == 0) {
			sites |= kBTree;
		} else if (n == 3 && std::strncmp(p, "all", 3) == 0) {
			sites |= kAll;
		} else if (n == 4 && std::strncmp(p, "none", 4) == 0) {
			// nothing
		} else if (n != 0) {
			std::fprintf(stderr, "TIGON_LOCK_SITES=%s: unknown site '%.*s' (use latch, btree, all or none)\n", text, (int)n, p);
			std::abort();
		}
		p += n;
		if (*p == ',') {
			p++;
		}
	}
	return sites;
}

// Read once; the answer cannot change while latches exist.
inline unsigned sites()
{
	static const unsigned value = parse_sites(std::getenv("TIGON_LOCK_SITES"));
	return value;
}

inline bool latch()
{
	return (sites() & kLatch) != 0;
}

inline bool btree()
{
	return (sites() & kBTree) != 0;
}

typedef int (*register_fn)(pthread_mutex_t *, const char *);

// The shim's registration hook, or null when the shim is not preloaded.
// Looked up at run time: a weak reference would be resolved to null when the
// (non-PIE) executable is linked.
inline register_fn shim_register()
{
	static const register_fn fn = reinterpret_cast<register_fn>(dlsym(RTLD_DEFAULT, "mutex_shim_register"));
	return fn;
}

// pthread_mutex_init for a site's mutex, registered with the shim.
inline int mutex_init(pthread_mutex_t *m, const char *site)
{
	int rc = pthread_mutex_init(m, nullptr);
	register_fn fn = shim_register();
	if (rc == 0 && fn != nullptr) {
		fn(m, site);
	}
	return rc;
}

// ─── Co-located lock storage (the shim's site path "colocated") ─────────────
// The shim can build the lock it injects in memory the target allocates next
// to the mutex, instead of on its own heap: the lock then shares the cache
// lines of the data it guards. TwoPLMetadataInit asks how many bytes a latch
// needs and allocates them right after the record's metadata.

typedef size_t (*storage_fn)(const char *);
typedef int (*register_at_fn)(pthread_mutex_t *, const char *, void *, size_t);

// Bytes of storage to put next to each latch-site mutex, 8-byte aligned, or
// 0: no shim, the latch site off, or the shim builds its locks itself (any
// path but colocated). Asked once; the answer is fixed for the run.
inline size_t latch_storage()
{
	static const size_t bytes = []() -> size_t {
		if (!latch()) {
			return 0;
		}
		storage_fn fn = reinterpret_cast<storage_fn>(dlsym(RTLD_DEFAULT, "mutex_shim_site_storage"));
		return fn != nullptr ? fn("latch") : 0;
	}();
	return bytes;
}

// mutex_init, giving the shim `bytes` of `storage` (latch_storage() of them)
// to build the mutex's lock in. The storage must outlive the mutex.
inline int mutex_init_at(pthread_mutex_t *m, const char *site, void *storage, size_t bytes)
{
	static const register_at_fn at = reinterpret_cast<register_at_fn>(dlsym(RTLD_DEFAULT, "mutex_shim_register_at"));
	int rc = pthread_mutex_init(m, nullptr);
	if (rc != 0) {
		return rc;
	}
	if (at != nullptr) {
		at(m, site, storage, bytes);
	} else if (register_fn fn = shim_register()) {
		fn(m, site);
	}
	return rc;
}

// ─── Contention counters ─────────────────────────────────────────────────────
// One block per thread, written only by that thread with plain loads and
// stores (no read-modify-write on the hot path), read by the coordinator. A
// block is never freed, so a thread that has exited still counts.
struct alignas(64) SiteCounters {
	// latch site: every acquisition, and those that found the latch held
	// (a trylock failed first; the thread then waited)
	std::atomic<uint64_t> latch_acquisitions{ 0 };
	std::atomic<uint64_t> latch_contended{ 0 };
	// btree site: nodes write-locked; reads that found a node write-locked
	// (the thread then waited for the writer, in the node's mutex with the
	// site on, by restarting with back-off with it off); upgrades that failed
	// (the version moved, a scan held the node, or the node's mutex was
	// busy); operations restarted
	std::atomic<uint64_t> btree_write_locks{ 0 };
	std::atomic<uint64_t> btree_lock_waits{ 0 };
	std::atomic<uint64_t> btree_upgrade_failures{ 0 };
	std::atomic<uint64_t> btree_restarts{ 0 };
	SiteCounters *next = nullptr;
};

inline std::atomic<SiteCounters *> &counter_list()
{
	static std::atomic<SiteCounters *> head{ nullptr };
	return head;
}

inline SiteCounters &counters()
{
	static thread_local SiteCounters *mine = nullptr;
	if (mine == nullptr) {
		SiteCounters *block = new SiteCounters();
		SiteCounters *head = counter_list().load(std::memory_order_relaxed);
		do {
			block->next = head;
		} while (!counter_list().compare_exchange_weak(head, block, std::memory_order_release, std::memory_order_relaxed));
		mine = block;
	}
	return *mine;
}

// One more, from the owning thread: a load and a store, no atomic RMW.
inline void bump(std::atomic<uint64_t> &counter)
{
	counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

struct SiteTotals {
	uint64_t latch_acquisitions = 0, latch_contended = 0;
	uint64_t btree_write_locks = 0, btree_lock_waits = 0, btree_upgrade_failures = 0, btree_restarts = 0;

	SiteTotals &operator+=(const SiteTotals &o)
	{
		latch_acquisitions += o.latch_acquisitions;
		latch_contended += o.latch_contended;
		btree_write_locks += o.btree_write_locks;
		btree_lock_waits += o.btree_lock_waits;
		btree_upgrade_failures += o.btree_upgrade_failures;
		btree_restarts += o.btree_restarts;
		return *this;
	}
	SiteTotals operator-(const SiteTotals &o) const
	{
		SiteTotals d;
		d.latch_acquisitions = latch_acquisitions - o.latch_acquisitions;
		d.latch_contended = latch_contended - o.latch_contended;
		d.btree_write_locks = btree_write_locks - o.btree_write_locks;
		d.btree_lock_waits = btree_lock_waits - o.btree_lock_waits;
		d.btree_upgrade_failures = btree_upgrade_failures - o.btree_upgrade_failures;
		d.btree_restarts = btree_restarts - o.btree_restarts;
		return d;
	}
};

// Every thread's counters so far.
inline SiteTotals snapshot()
{
	SiteTotals t;
	for (SiteCounters *c = counter_list().load(std::memory_order_acquire); c != nullptr; c = c->next) {
		t.latch_acquisitions += c->latch_acquisitions.load(std::memory_order_relaxed);
		t.latch_contended += c->latch_contended.load(std::memory_order_relaxed);
		t.btree_write_locks += c->btree_write_locks.load(std::memory_order_relaxed);
		t.btree_lock_waits += c->btree_lock_waits.load(std::memory_order_relaxed);
		t.btree_upgrade_failures += c->btree_upgrade_failures.load(std::memory_order_relaxed);
		t.btree_restarts += c->btree_restarts.load(std::memory_order_relaxed);
	}
	return t;
}

// The line mutex_benchmark's runner reads (scripts/runner.py).
inline void print_totals(const SiteTotals &t, double seconds)
{
	std::fprintf(stderr,
		     "site_stats: sites=%s%s%s measured_s=%.3f latch.acquisitions=%llu latch.contended=%llu "
		     "btree.write_locks=%llu btree.lock_waits=%llu btree.upgrade_failures=%llu btree.restarts=%llu\n",
		     sites() == 0 ? "none" : "", latch() ? "latch" : "", btree() ? (latch() ? ",btree" : "btree") : "", seconds,
		     (unsigned long long)t.latch_acquisitions, (unsigned long long)t.latch_contended, (unsigned long long)t.btree_write_locks,
		     (unsigned long long)t.btree_lock_waits, (unsigned long long)t.btree_upgrade_failures, (unsigned long long)t.btree_restarts);
}

} // namespace tigon_sites

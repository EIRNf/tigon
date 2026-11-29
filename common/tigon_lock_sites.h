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

#include <dlfcn.h>
#include <pthread.h>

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

} // namespace tigon_sites

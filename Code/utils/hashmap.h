#pragma once

// Type-generic hash map.
//
//     typedef struct { int key; const char *value; } Entry;
//     Entry *map = NULL;
//     hm_put_handle(map, 42, "answer");
//     printf("%s\n", hm_get(map, 42));
//     hm_del_handle(map, 42);
//     hm_free_handle(map);
//
// The entry type must have fields named `key` and `value`. Keys are hashed by
// their object representation, so they must be byte-comparable. String keys
// should use strmap.h instead.
//
// The pointer points at the entry array. One metadata block lives directly
// before it, and the bucket index is a separate allocation. The handle must be
// an lvalue variable; arguments are evaluated exactly once.
//
// APIs whose name ends in `_handle` may replace the handle variable itself.
// They require a modifiable lvalue. All other APIs leave the handle alone.
// Do not mutate the map while iterating it.
//
// hm_get() returns a zero value for a missing key. Use hm_geti() < 0,
// hm_has(), or hm_getp() to distinguish missing from a stored zero.
//
// Allocation failure aborts the process.
//
// Requires GNU C extensions.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#	define HM_UNUSED __attribute__((unused))
#else
#	define HM_UNUSED
#endif

typedef struct HmBucket {
	uint64_t hash;   // 0 = empty, 1 = tombstone, otherwise a live hash
	size_t index;    // entry index for a live bucket
} HmBucket;

typedef struct HmHeader {
	size_t size;           // number of live entries
	size_t capacity;       // number of allocated entries
	size_t bucket_count;   // power of two
	size_t used;           // live buckets
	size_t tombstones;     // deleted buckets
	HmBucket *buckets;
	// Keeps sizeof(HmHeader) a multiple of max_align_t, so the entry array
	// that follows it is properly aligned.
	max_align_t align_pad;
} HmHeader;

#define HM_MIN_BUCKETS 8
#define HM_MIN_CAPACITY 4

#define hm_header(a) ((HmHeader *)(a) - 1)

static inline HM_UNUSED const HmHeader *hm_const_header(const void *a) {
	return (const HmHeader *)a - 1;
}

static inline HM_UNUSED uint64_t hm_hash_bytes(const void *key, size_t size) {
	const unsigned char *bytes = key;
	uint64_t hash = UINT64_C(14695981039346656037);
	for(size_t i = 0; i < size; ++i) {
		hash ^= bytes[i];
		hash *= UINT64_C(1099511628211);
	}
	hash ^= hash >> 33;
	hash *= UINT64_C(0xff51afd7ed558ccd);
	hash ^= hash >> 33;
	hash *= UINT64_C(0xc4ceb9fe1a85ec53);
	hash ^= hash >> 33;
	if(hash < 2) {
		hash += 2;
	}
	return hash;
}

static inline HM_UNUSED size_t hm_lenf(const void *a) {
	return a != NULL ? hm_const_header(a)->size : 0;
}

static inline HM_UNUSED size_t hm_capf(const void *a) {
	return a != NULL ? hm_const_header(a)->capacity : 0;
}

static inline HM_UNUSED void *hm_entry(const void *a, size_t elemsize,
									   size_t index) {
	return (char *)a + index * elemsize;
}

static inline HM_UNUSED const void *hm_key(const void *a, size_t elemsize,
										   size_t keyoffset, size_t index) {
	return (const char *)hm_entry(a, elemsize, index) + keyoffset;
}

// Bucket slot holding `key`, or -1.
static inline HM_UNUSED ptrdiff_t hm_find_bucket(const void *a, size_t elemsize,
												 size_t keyoffset,
												 const void *key,
												 size_t keysize,
												 uint64_t hash) {
	const HmHeader *h = hm_const_header(a);
	size_t mask = h->bucket_count - 1;
	size_t slot = (size_t)hash & mask;
	for(size_t probe = 0; probe < h->bucket_count; ++probe) {
		const HmBucket *bucket = &h->buckets[slot];
		if(bucket->hash == 0) {
			return -1;
		}
		if(bucket->hash == hash &&
		   memcmp(hm_key(a, elemsize, keyoffset, bucket->index), key, keysize) == 0) {
			return (ptrdiff_t)slot;
		}
		slot = (slot + 1) & mask;
	}
	return -1;
}

// Slot to use for inserting `key`: the live slot if it exists, else the first
// tombstone on the probe path, else the first empty slot.
static inline HM_UNUSED size_t hm_find_insert_slot(const void *a,
												   size_t elemsize,
												   size_t keyoffset,
												   const void *key,
												   size_t keysize,
												   uint64_t hash,
												   bool *found) {
	const HmHeader *h = hm_const_header(a);
	size_t mask = h->bucket_count - 1;
	size_t slot = (size_t)hash & mask;
	size_t tombstone = SIZE_MAX;
	for(size_t probe = 0; probe < h->bucket_count; ++probe) {
		const HmBucket *bucket = &h->buckets[slot];
		if(bucket->hash == 0) {
			*found = false;
			return tombstone != SIZE_MAX ? tombstone : slot;
		}
		if(bucket->hash == 1) {
			if(tombstone == SIZE_MAX) {
				tombstone = slot;
			}
		} else if(bucket->hash == hash &&
				  memcmp(hm_key(a, elemsize, keyoffset, bucket->index), key, keysize) == 0) {
			*found = true;
			return slot;
		}
		slot = (slot + 1) & mask;
	}
	abort();   // the load factor invariant guarantees an empty slot
}

// Rebuild the bucket table. `a` is the entry array.
static inline HM_UNUSED void hm_rehash(HmHeader *h, void *a, size_t elemsize,
									   size_t keyoffset, size_t keysize,
									   size_t count) {
	if(count < HM_MIN_BUCKETS) {
		count = HM_MIN_BUCKETS;
	}
	if((count & (count - 1)) != 0) {
		abort();
	}
	if(count > SIZE_MAX / sizeof(HmBucket)) {
		abort();
	}
	HmBucket *buckets = calloc(count, sizeof *buckets);
	if(buckets == NULL) {
		abort();
	}
	HmBucket *old = h->buckets;
	h->buckets = buckets;
	h->bucket_count = count;
	h->used = 0;
	h->tombstones = 0;

	size_t mask = count - 1;
	for(size_t i = 0; i < h->size; ++i) {
		const void *key = hm_key(a, elemsize, keyoffset, i);
		uint64_t hash = hm_hash_bytes(key, keysize);
		size_t slot = (size_t)hash & mask;
		while(buckets[slot].hash != 0) {
			slot = (slot + 1) & mask;
		}
		buckets[slot].hash = hash;
		buckets[slot].index = i;
		++h->used;
	}
	free(old);
}

// Ensure the bucket table can hold `add` more entries at load <= 3/4.
static inline HM_UNUSED void hm_buckets_reserve(HmHeader *h, void *a,
												size_t elemsize,
												size_t keyoffset,
												size_t keysize,
												size_t add) {
	size_t occupied = h->used + h->tombstones;
	if(occupied < h->used || add > SIZE_MAX - occupied) {
		abort();
	}
	occupied += add;
	if(h->bucket_count != 0 &&
	   occupied <= h->bucket_count - h->bucket_count / 4) {
		return;
	}

	size_t needed = h->used;
	if(add > SIZE_MAX - needed) {
		abort();
	}
	needed += add;

	size_t count = h->bucket_count != 0 ? h->bucket_count : HM_MIN_BUCKETS;
	while(needed > count - count / 4) {
		if(count > SIZE_MAX / 2) {
			abort();
		}
		count *= 2;
	}
	hm_rehash(h, a, elemsize, keyoffset, keysize, count);
}

// Grow the entry array so it can hold `addlen` more entries.
static inline HM_UNUSED void *hm_growf(void *a, size_t elemsize, size_t addlen) {
	HmHeader *h = a != NULL ? hm_header(a) : NULL;
	size_t size = h != NULL ? h->size : 0;
	size_t capacity = h != NULL ? h->capacity : 0;
	size_t needed = size + addlen;
	if(needed < size) {
		abort();
	}
	if(needed <= capacity) {
		return a;
	}

	size_t new_capacity = capacity != 0 ? capacity : HM_MIN_CAPACITY;
	while(new_capacity < needed) {
		if(new_capacity > SIZE_MAX / 2) {
			new_capacity = needed;
			break;
		}
		new_capacity *= 2;
	}
	if(elemsize != 0 &&
	   new_capacity > (SIZE_MAX - sizeof(HmHeader)) / elemsize) {
		abort();
	}

	if(h == NULL) {
		HmHeader *new_header = calloc(1, sizeof(HmHeader) + new_capacity * elemsize);
		if(new_header == NULL) {
			abort();
		}
		new_header->capacity = new_capacity;
		return (void *)(new_header + 1);
	}

	HmHeader *new_header = realloc(h, sizeof(HmHeader) + new_capacity * elemsize);
	if(new_header == NULL) {
		abort();
	}
	new_header->capacity = new_capacity;
	return (void *)(new_header + 1);
}

// Entry index for `key`, or -1.
static inline HM_UNUSED ptrdiff_t hm_getif(const void *a, size_t elemsize,
										   size_t keyoffset,
										   const void *key, size_t keysize) {
	if(a == NULL) {
		return -1;
	}
	const HmHeader *h = hm_const_header(a);
	if(h->bucket_count == 0) {
		return -1;
	}
	uint64_t hash = hm_hash_bytes(key, keysize);
	ptrdiff_t slot = hm_find_bucket(a, elemsize, keyoffset, key, keysize, hash);
	return slot < 0 ? -1 : (ptrdiff_t)h->buckets[slot].index;
}

// Insert or find `key`, write the key bytes, and return the entry. The caller
// writes the value field. May replace the handle through `ap`.
static inline HM_UNUSED void *hm_putf(void **ap, size_t elemsize,
									  size_t keyoffset,
									  const void *key, size_t keysize) {
	void *a = *ap;
	size_t size = a != NULL ? hm_header(a)->size : 0;
	if(size == SIZE_MAX) {
		abort();
	}
	a = hm_growf(a, elemsize, 1);
	HmHeader *h = hm_header(a);
	hm_buckets_reserve(h, a, elemsize, keyoffset, keysize, 1);

	uint64_t hash = hm_hash_bytes(key, keysize);
	bool found;
	size_t slot = hm_find_insert_slot(a, elemsize, keyoffset, key, keysize, hash, &found);
	size_t index;
	if(found) {
		index = h->buckets[slot].index;
	} else {
		index = h->size;
		memcpy(hm_entry(a, elemsize, index) + keyoffset, key, keysize);
		if(h->buckets[slot].hash == 1) {
			--h->tombstones;
		}
		h->buckets[slot].hash = hash;
		h->buckets[slot].index = index;
		++h->used;
		++h->size;
	}
	*ap = a;
	return hm_entry(a, elemsize, index);
}

// Remove `key`. Returns the handle, which may change. Returns 1 via `removed`
// when present.
static inline HM_UNUSED void *hm_delf(void *a, size_t elemsize, size_t keyoffset,
									  const void *key, size_t keysize,
									  int *removed) {
	*removed = 0;
	if(a == NULL) {
		return a;
	}
	HmHeader *h = hm_header(a);
	if(h->bucket_count == 0) {
		return a;
	}
	uint64_t hash = hm_hash_bytes(key, keysize);
	ptrdiff_t slot = hm_find_bucket(a, elemsize, keyoffset, key, keysize, hash);
	if(slot < 0) {
		return a;
	}

	size_t index = h->buckets[slot].index;
	size_t last = h->size - 1;
	h->buckets[slot].hash = 1;
	h->buckets[slot].index = SIZE_MAX;
	--h->used;
	++h->tombstones;

	if(index != last) {
		memcpy(hm_entry(a, elemsize, index),
			   hm_entry(a, elemsize, last),
			   elemsize);
		const void *moved_key = hm_key(a, elemsize, keyoffset, index);
		ptrdiff_t moved = hm_find_bucket(a, elemsize, keyoffset, moved_key, keysize, hm_hash_bytes(moved_key, keysize));
		if(moved < 0) {
			abort();
		}
		h->buckets[moved].index = index;
	}
	h->size = last;
	*removed = 1;

	if(h->tombstones > h->used && h->tombstones > HM_MIN_BUCKETS) {
		hm_rehash(h, a, elemsize, keyoffset, keysize, h->bucket_count);
	}
	return a;
}

// Ensure room for `n` total entries. May replace the handle.
static inline HM_UNUSED void *hm_reservef(void **ap, size_t elemsize,
										  size_t keyoffset, size_t keysize,
										  size_t n) {
	if(n == 0) {
		return *ap;
	}
	void *a = *ap;
	size_t size = a != NULL ? hm_header(a)->size : 0;
	if(n > size) {
		a = hm_growf(a, elemsize, n - size);
	}
	HmHeader *h = hm_header(a);
	if(n > h->size) {
		hm_buckets_reserve(h, a, elemsize, keyoffset, keysize, n - h->size);
	}
	*ap = a;
	return a;
}

// Drop all entries but keep the storage.
static inline HM_UNUSED void hm_clearf(void *a) {
	if(a == NULL) {
		return;
	}
	HmHeader *h = hm_header(a);
	if(h->bucket_count != 0) {
		memset(h->buckets, 0, h->bucket_count * sizeof *h->buckets);
	}
	h->size = 0;
	h->used = 0;
	h->tombstones = 0;
}

// Private: free the map. The handle must be replaced with NULL by the caller.
static inline HM_UNUSED void hm_freef(void *a) {
	if(a == NULL) {
		return;
	}
	HmHeader *h = hm_header(a);
	free(h->buckets);
	free(h);
}

// Insert or replace `key`. The key expression is evaluated once.
#define hm_put_handle(m, k, v)                                                                                                           \
	do {                                                                                                                                 \
		typeof(m) *hm_priv_ptr = &(m);                                                                                                   \
		typeof((*hm_priv_ptr)->key) hm_priv_key = (k);                                                                                   \
		typeof(*hm_priv_ptr) hm_priv_entry =                                                                                             \
			hm_putf((void **)hm_priv_ptr, sizeof **hm_priv_ptr, offsetof(typeof(**hm_priv_ptr), key), &hm_priv_key, sizeof hm_priv_key); \
		hm_priv_entry->key = hm_priv_key;                                                                                                \
		hm_priv_entry->value = (v);                                                                                                      \
	} while(0)

#define hm_len(m) hm_lenf(m)
#define hm_cap(m) hm_capf(m)
#define hm_empty(m) (hm_lenf(m) == 0)

// Entry index or -1.
#define hm_geti(m, k)                                                                                                \
	({                                                                                                               \
		typeof(m) hm_priv_m = (m);                                                                                   \
		typeof((hm_priv_m)->key) hm_priv_key = (k);                                                                  \
		hm_getif(hm_priv_m, sizeof *hm_priv_m, offsetof(typeof(*hm_priv_m), key), &hm_priv_key, sizeof hm_priv_key); \
	})

// Entry pointer, or NULL.
#define hm_getp(m, k)                                                                                           \
	({                                                                                                          \
		typeof(m) hm_priv_m = (m);                                                                              \
		typeof((hm_priv_m)->key) hm_priv_key = (k);                                                             \
		ptrdiff_t hm_priv_i = hm_getif(                                                                         \
			hm_priv_m, sizeof *hm_priv_m, offsetof(typeof(*hm_priv_m), key), &hm_priv_key, sizeof hm_priv_key); \
		hm_priv_i < 0 ? NULL : &hm_priv_m[hm_priv_i];                                                           \
	})

// Zero value for a missing key.
#define hm_get(m, k)                                                                                            \
	({                                                                                                          \
		typeof(m) hm_priv_m = (m);                                                                              \
		typeof((hm_priv_m)->key) hm_priv_key = (k);                                                             \
		ptrdiff_t hm_priv_i = hm_getif(                                                                         \
			hm_priv_m, sizeof *hm_priv_m, offsetof(typeof(*hm_priv_m), key), &hm_priv_key, sizeof hm_priv_key); \
		typeof((hm_priv_m)->value) hm_priv_value = {0};                                                         \
		if(hm_priv_i >= 0) {                                                                                    \
			hm_priv_value = hm_priv_m[hm_priv_i].value;                                                         \
		}                                                                                                       \
		hm_priv_value;                                                                                          \
	})

#define hm_has(m, k) (hm_geti(m, k) >= 0)

// Remove `key`. May replace the handle.
#define hm_del_handle(m, k)                                                                                                                                   \
	do {                                                                                                                                                      \
		typeof(m) *hm_priv_ptr = &(m);                                                                                                                        \
		typeof((*hm_priv_ptr)->key) hm_priv_key = (k);                                                                                                        \
		int hm_priv_removed;                                                                                                                                  \
		*hm_priv_ptr = hm_delf(*hm_priv_ptr, sizeof **hm_priv_ptr, offsetof(typeof(**hm_priv_ptr), key), &hm_priv_key, sizeof hm_priv_key, &hm_priv_removed); \
		(void)hm_priv_removed;                                                                                                                                \
	} while(0)

// Ensure room for `n` total entries. May replace the handle.
#define hm_reserve_handle(m, n)                                                                                                  \
	do {                                                                                                                         \
		typeof(m) *hm_priv_ptr = &(m);                                                                                           \
		*hm_priv_ptr = hm_reservef(                                                                                              \
			(void **)hm_priv_ptr, sizeof **hm_priv_ptr, offsetof(typeof(**hm_priv_ptr), key), sizeof((*hm_priv_ptr)->key), (n)); \
	} while(0)

// Drop all entries but keep the storage.
#define hm_clear(m)                    \
	do {                               \
		typeof(m) *hm_priv_ptr = &(m); \
		hm_clearf(*hm_priv_ptr);       \
	} while(0)

// Free the storage and set the handle to NULL.
#define hm_free_handle(m)              \
	do {                               \
		typeof(m) *hm_priv_ptr = &(m); \
		hm_freef(*hm_priv_ptr);        \
		*hm_priv_ptr = NULL;           \
	} while(0)

// Iterate live entries as `typeof(m) e`. The map must not be mutated.
#define hm_foreach(m, e)                                                                                                                    \
	for(typeof(m) hm_priv_map = (m), e = hm_priv_map, hm_priv_end = hm_priv_map != NULL ? hm_priv_map + hm_lenf(hm_priv_map) : hm_priv_map; \
		e != NULL && e < hm_priv_end;                                                                                                       \
		++e)

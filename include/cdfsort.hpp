// SPDX-License-Identifier: MIT
// cdfsort.hpp -- CDF-balanced MSD sort, header-only, C++17, GCC/Clang.
//
//   cdfsort::sort(T* data, size_t n)   T in {int32,uint32,int64,uint64,float,double}
//   cdfsort::release_scratch()         optional cleanup of thread-local scratch memory
//
// Core design: an MSD bucket sort whose bucket boundaries are chosen from the data's own
// distribution so every bucket receives roughly the same number of keys.
//   * Small key universes (range < 4096): single-pass exact counting sort, 0 heap scratch.
//   * Large arrays (m > 65,536): learn a piecewise-linear CDF from a randomized sample
//     (cell counts only, no sample sort), use it as an O(1) monotone bucket map, scatter once.
//     - Dominant-mode isolation: if a key occupies >= 1/3 of the sample, compact non-mode
//       keys into O(lt + gt) scratch, fill the mode span once, and skip recursing on it.
//     - Outlier-resilient path: if extreme outliers collapse the inner ~96.8% quantile band
//       into fewer than 16 cells, re-bin the inner sample over [inner_lo, inner_hi] and reserve
//       buckets 0 and B-1 for the outlier tails.
//   * Mid-size arrays (m <= 65,536): exact cell histogram merged into equal-mass buckets.
//   * Tiny buckets (m <= 32): fused copy + insertion sort.
//   * Presorted / reversed / nearly-ordered fast paths (partial tail/head sort + merge).
//   * Shared thread-local workspace (~512 KiB tables + up to 32 MiB reusable scratch buffer
//     shared across all key types; arrays exceeding 32 MiB use scoped THP scratch).
// Floats use an order-preserving bit mapping via strict-aliasing-safe memcpy
// (-0.0 sorts before +0.0; NaNs sort to the ends by sign bit, i.e. IEEE totalOrder).
// Arrays larger than 2^32 - 1 elements fall back to std::sort.
#pragma once
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

#ifndef CDFSORT_INS_N
#define CDFSORT_INS_N 32        // buckets up to this size are insertion-sorted
#endif
#ifndef CDFSORT_TARGET
#define CDFSORT_TARGET 8        // desired average bucket size at the exact-histogram level
#endif
#ifndef CDFSORT_BMAX
#define CDFSORT_BMAX 2048       // max buckets per sampled-CDF partition step
#endif
#ifndef CDFSORT_BMAX_EXACT
#define CDFSORT_BMAX_EXACT 2048 // max buckets at the exact-histogram level (st = 8 KiB)
#endif
#ifndef CDFSORT_COUNT_MAX
#define CDFSORT_COUNT_MAX 4096  // direct counting sort when off(hi, lo) < COUNT_MAX
#endif
#ifndef CDFSORT_MODEL_N
#define CDFSORT_MODEL_N 65536   // above this size use sampled CDF model, below it exact histogram
#endif
#ifndef CDFSORT_SAMPLE_MULT
#define CDFSORT_SAMPLE_MULT 4   // sample size = SAMPLE_MULT * buckets
#endif
#ifndef CDFSORT_NEARLY
#define CDFSORT_NEARLY 16       // < n/NEARLY inversions triggers nearly-ordered run-merge check
#endif
#ifndef CDFSORT_CBITS_DELTA
#define CDFSORT_CBITS_DELTA 0   // exact-histogram cells = 2^(bitlen(m) + delta)
#endif
#ifndef CDFSORT_HUGEPAGES
#define CDFSORT_HUGEPAGES 1     // request Linux transparent huge pages on large scratch buffers
#endif
#ifndef CDFSORT_TLS_SCRATCH_BYTES
#define CDFSORT_TLS_SCRATCH_BYTES (size_t(32) << 20)  // max per-thread shared scratch cache (32 MiB)
#endif
#if CDFSORT_HUGEPAGES && defined(__linux__)
#include <stdlib.h>
#include <sys/mman.h>
#endif

namespace cdfsort {
namespace detail {

typedef uint64_t u64;
typedef uint32_t u32;
typedef uint16_t u16;

static inline u64 splitmix64(u64 x) {
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

static inline u64 runtime_seed(const void* ptr, size_t n) {
  static thread_local u64 counter = 0;
  u64 t = (u64)std::chrono::steady_clock::now().time_since_epoch().count();
  return splitmix64(t ^ (u64)(uintptr_t)ptr ^ ((u64)n * 0xD6E8FEB86659FD93ull) ^ (++counter));
}

// Strict-aliasing-safe element accessors (compile to plain loads/stores at -O2/-O3).
template <class T, class Storage>
static inline T load_key(const Storage* p, size_t i) {
  if constexpr (std::is_same_v<T, Storage>) {
    return p[i];
  } else {
    T v;
    memcpy(&v, p + i, sizeof(T));
    return v;
  }
}

template <class T, class Storage>
static inline void store_key(Storage* p, size_t i, T v) {
  if constexpr (std::is_same_v<T, Storage>) {
    p[i] = v;
  } else {
    memcpy(p + i, &v, sizeof(T));
  }
}

template <class T>
static inline T load_packed(const unsigned char* p, size_t i) {
  T v;
  memcpy(&v, p + i * sizeof(T), sizeof(T));
  return v;
}

template <class T>
static inline void store_packed(unsigned char* p, size_t i, T v) {
  memcpy(p + i * sizeof(T), &v, sizeof(T));
}

template <class T>
static inline T from_unsigned_bits(u64 u) {
  typedef typename std::make_unsigned<T>::type UT;
  UT tu = (UT)u;
  T v;
  memcpy(&v, &tu, sizeof(T));
  return v;
}

template <class T, class Storage>
static inline void fill_keys(Storage* p, size_t n, T v) {
  if constexpr (std::is_same_v<T, Storage>) {
    std::fill_n(p, n, v);
  } else {
    for (size_t i = 0; i < n; i++) store_key<T>(p, i, v);
  }
}

template <class T, class Storage>
static inline void reverse_storage(Storage* a, size_t n) {
  if constexpr (std::is_same_v<T, Storage>) {
    std::reverse(a, a + n);
  } else {
    for (size_t i = 0, j = n; i < --j; i++) {
      T x = load_key<T>(a, i);
      T y = load_key<T>(a, j);
      store_key<T>(a, i, y);
      store_key<T>(a, j, x);
    }
  }
}

template <class T, class Storage>
static inline void ins_sort(Storage* a, size_t n) {
  for (size_t i = 1; i < n; i++) {
    T v = load_key<T>(a, i);
    size_t j = i;
    while (j > 0 && load_key<T>(a, j - 1) > v) {
      store_key<T>(a, j, load_key<T>(a, j - 1));
      j--;
    }
    store_key<T>(a, j, v);
  }
}

// Fused copy + insertion sort: reads s, writes the sorted result to d.
template <class T, class SrcStorage, class DstStorage>
static inline void ins_to(const SrcStorage* s, DstStorage* d, size_t n) {
  if (n == 0) return;
  store_key<T>(d, 0, load_key<T>(s, 0));
  for (size_t i = 1; i < n; i++) {
    T v = load_key<T>(s, i);
    size_t j = i;
    while (j > 0 && load_key<T>(d, j - 1) > v) {
      store_key<T>(d, j, load_key<T>(d, j - 1));
      j--;
    }
    store_key<T>(d, j, v);
  }
}

template <class T, class Storage>
static inline void minmax(const Storage* a, size_t n, T& lo, T& hi) {
  T l = load_key<T>(a, 0), h = l;
  for (size_t i = 1; i < n; i++) {
    T v = load_key<T>(a, i);
    l = v < l ? v : l;
    h = v > h ? v : h;
  }
  lo = l; hi = h;
}

template <class T, class Storage>
static inline void std_sort_storage(Storage* a, size_t n) {
  if constexpr (std::is_same_v<T, Storage>) {
    std::sort(a, a + n);
  } else {
    std::sort(a, a + n, [](const Storage& x, const Storage& y) {
      T ux, uy;
      memcpy(&ux, &x, sizeof(T));
      memcpy(&uy, &y, sizeof(T));
      return ux < uy;
    });
  }
}

// Scratch buffer; for big arrays on Linux it is 2MB-aligned and marked for transparent huge pages.
template <class T>
struct Scratch {
  T* p = nullptr;
  size_t cap = 0;
  bool huge = false;

  Scratch() = default;
  explicit Scratch(size_t n) { allocate(n); }
  ~Scratch() { release(); }

  void allocate(size_t n) {
    release();
    if (n == 0) return;
#if CDFSORT_HUGEPAGES && defined(__linux__)
    const size_t bytes = n * sizeof(T), HP = size_t(2) << 20;
    if (bytes >= 4 * HP) {
      void* q = nullptr;
      size_t rounded = (bytes + HP - 1) & ~(HP - 1);
      if (posix_memalign(&q, HP, rounded) == 0) {
        madvise(q, rounded, MADV_HUGEPAGE);
        p = static_cast<T*>(q);
        cap = n;
        huge = true;
        return;
      }
    }
#endif
    p = static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t(64)));
    cap = n;
    huge = false;
  }

  void release() {
    if (!p) return;
    if (huge) free(p); else ::operator delete(p, std::align_val_t(64));
    p = nullptr;
    cap = 0;
    huge = false;
  }

  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
};

// Single per-thread workspace shared across all primitive key types.
struct Workspace {
  static constexpr size_t BMAXN = CDFSORT_BMAX;
  static constexpr size_t BMAX_EXACT = CDFSORT_BMAX_EXACT;
  static constexpr size_t BUF_MAX = (BMAXN > BMAX_EXACT ? BMAXN : BMAX_EXACT);
  static constexpr size_t CELLS_MAX = size_t(1) << 16;
  static constexpr size_t SAMPLE_CAP = CDFSORT_SAMPLE_MULT * BMAXN;
  static constexpr int MAXD = 6;

  u32 start[MAXD + 1][BUF_MAX + 2];  // bucket boundaries per recursion depth
  u32 pos[BUF_MAX + 2];
  u32 tb[CELLS_MAX + 2];             // histogram / CDF table
  u16 map[CELLS_MAX + 2];            // cell -> bucket (exact path)
  alignas(8) unsigned char sample_bytes[SAMPLE_CAP * sizeof(u64)];
  Scratch<unsigned char> tls_scratch;
  u64 base_seed = 0;
};

static inline std::unique_ptr<Workspace>& thread_workspace_ptr() {
  static thread_local std::unique_ptr<Workspace> inst;
  return inst;
}

static inline Workspace& thread_workspace() {
  auto& inst = thread_workspace_ptr();
  if (!inst) inst.reset(new Workspace);
  return *inst;
}

// Leases either the shared thread-local byte buffer (when bytes <= CDFSORT_TLS_SCRATCH_BYTES)
// or a scoped temporary buffer for larger arrays. Never re-entered while active.
template <class T>
struct ScratchLease {
  T* p = nullptr;
  Scratch<T> owned;

  ScratchLease(Workspace& ws, size_t n) {
    const size_t bytes = n * sizeof(T);
    if (bytes <= CDFSORT_TLS_SCRATCH_BYTES) {
      if (ws.tls_scratch.cap < bytes) ws.tls_scratch.allocate(bytes);
      p = reinterpret_cast<T*>(ws.tls_scratch.p);
    } else {
      owned.allocate(n);
      p = owned.p;
    }
  }
  ScratchLease(const ScratchLease&) = delete;
  ScratchLease& operator=(const ScratchLease&) = delete;
};

template <class T>
struct Sorter {
  typedef typename std::make_unsigned<T>::type UT;
  static constexpr size_t INS_N = CDFSORT_INS_N;
  static constexpr size_t BMAXN = Workspace::BMAXN;
  static constexpr size_t BMAX_EXACT = Workspace::BMAX_EXACT;
  static constexpr size_t COUNT_MAX = CDFSORT_COUNT_MAX;
  static constexpr size_t MODEL_N = CDFSORT_MODEL_N;
  static constexpr int MAXD = Workspace::MAXD;

  Workspace& ws;
  explicit Sorter(Workspace& w) : ws(w) {}

  // offset of x above lo, as an unsigned 64-bit number (works for signed T via wraparound)
  static inline u64 off(T x, T lo) { return (u64)(UT)((UT)x - (UT)lo); }

  // Direct single-pass counting sort when off(hi, lo) < COUNT_MAX. Safe even if src == dst.
  template <class SrcStorage, class DstStorage>
  void small_range_sort(const SrcStorage* src, DstStorage* dst, size_t m, T lo, u64 range) {
    const size_t cells = (size_t)range + 1;
    memset(ws.tb, 0, cells * sizeof(u32));
    for (size_t i = 0; i < m; i++) ws.tb[off(load_key<T>(src, i), lo)]++;
    size_t out = 0;
    for (size_t c = 0; c < cells; c++) {
      u32 cnt = ws.tb[c];
      if (cnt == 0) continue;
      fill_keys<T>(dst + out, cnt, from_unsigned_bits<T>((u64)(UT)lo + (u64)c));
      out += cnt;
    }
  }

  // Two-candidate Misra-Gries pass to detect a key occupying >= 1/3 of sample_bytes.
  bool find_dominant_mode(size_t s, T& mode_out) const {
    if (s < 12) return false;
    T c0 = load_packed<T>(ws.sample_bytes, 0), c1 = c0;
    size_t v0 = 0, v1 = 0;
    for (size_t i = 0; i < s; i++) {
      T x = load_packed<T>(ws.sample_bytes, i);
      if (v0 > 0 && x == c0) { v0++; }
      else if (v1 > 0 && x == c1) { v1++; }
      else if (v0 == 0) { c0 = x; v0 = 1; }
      else if (v1 == 0) { c1 = x; v1 = 1; }
      else { v0--; v1--; }
    }
    size_t cnt0 = 0, cnt1 = 0;
    for (size_t i = 0; i < s; i++) {
      T x = load_packed<T>(ws.sample_bytes, i);
      cnt0 += (x == c0);
      cnt1 += (x == c1);
    }
    if (cnt0 >= cnt1 && cnt0 >= s / 3) { mode_out = c0; return true; }
    if (cnt1 > cnt0 && cnt1 >= s / 3) { mode_out = c1; return true; }
    return false;
  }

  // Three-way split around `cand`: writes (< cand) to dst[0..c_lt) and (> cand) to
  // dst[c_lt+c_eq..m), leaving eq_dst[c_lt..c_lt+c_eq) filled with `cand`.
  template <class SrcStorage, class DstStorage, class EqStorage>
  void three_way_split(const SrcStorage* src, DstStorage* dst, EqStorage* eq_dst,
                       size_t m, T cand, size_t& c_lt, size_t& c_eq) {
    size_t lt = 0, eq = 0;
    for (size_t i = 0; i < m; i++) {
      T x = load_key<T>(src, i);
      lt += (x < cand);
      eq += (x == cand);
    }
    c_lt = lt;
    c_eq = eq;
    size_t p0 = 0, p2 = lt + eq;
    if (lt == 0) {
      for (size_t i = 0; i < m; i++) {
        T x = load_key<T>(src, i);
        if (x > cand) store_key<T>(dst, p2++, x);
      }
    } else if (p2 == m) {
      for (size_t i = 0; i < m; i++) {
        T x = load_key<T>(src, i);
        if (x < cand) store_key<T>(dst, p0++, x);
      }
    } else {
      for (size_t i = 0; i < m; i++) {
        T x = load_key<T>(src, i);
        if (x < cand) store_key<T>(dst, p0++, x);
        else if (x > cand) store_key<T>(dst, p2++, x);
      }
    }
    fill_keys<T>(eq_dst + lt, eq, cand);
  }

  template <class SrcStorage, class DstStorage, class BucketFn>
  void scatter_with_buckets(const SrcStorage* src, DstStorage* dst, size_t m, size_t B,
                            int depth, BucketFn&& bucket_of) {
    u32* st = ws.start[depth];
    u32* pos = ws.pos;
    memset(st, 0, (B + 2) * sizeof(u32));
    for (size_t i = 0; i < m; i++) st[bucket_of(load_key<T>(src, i)) + 1]++;
    for (size_t k = 0; k < B; k++) st[k + 1] += st[k];
    memcpy(pos, st, B * sizeof(u32));
    for (size_t i = 0; i < m; i++) {
      T x = load_key<T>(src, i);
      store_key<T>(dst, pos[bucket_of(x)]++, x);
    }
  }

  static inline u32 interp_cdf_bucket(const u32* TB, u64 x, int sh, u64 mask, u32 b_max) {
    size_t c = (size_t)(x >> sh);
    u64 fr = x & mask;
    u32 f32 = sh >= 32 ? (u32)(fr >> (sh - 32)) : (u32)(fr << (32 - sh));
    u32 t0 = TB[c];
    u32 b = t0 + (u32)(((u64)f32 * (TB[c + 1] - t0)) >> 32);
    return b <= b_max ? b : b_max;
  }

  // Samples `s` randomized keys into ws.sample_bytes and populates cell counts in ws.tb[0..cells].
  template <class SrcStorage>
  void build_sample_hist(const SrcStorage* src, size_t m, T lo, u64 range, int depth,
                         size_t& B_out, size_t& s_out, int& sh_out, size_t& cells_out) {
    const int L = 64 - __builtin_clzll(range);
    const int lg = 64 - __builtin_clzll((u64)m);
    size_t B = m / 64;
    const size_t b_cap = (m <= 262144) ? 512 : ((m <= 1048576) ? 1024 : BMAXN);
    if (B > b_cap) B = b_cap;
    if (B < 2) B = 2;
    size_t s = (size_t)CDFSORT_SAMPLE_MULT * B;
    if (s > m) s = m;
    int mbits = lg - 2;
    if (mbits < 6) mbits = 6;
    if (mbits > 16) mbits = 16;
    const int sh = L > mbits ? L - mbits : 0;
    const size_t cells = (size_t)(range >> sh) + 1;
    memset(ws.tb, 0, (cells + 1) * sizeof(u32));

    u64 rng = splitmix64(ws.base_seed ^ ((u64)m << 8) ^ (u64)depth);
    if (rng == 0) rng = 0x9E3779B97F4A7C15ull;
    for (size_t i = 0; i < s; i++) {
      rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
      size_t idx = (size_t)(((__uint128_t)rng * m) >> 64);
      T v = load_key<T>(src, idx);
      store_packed<T>(ws.sample_bytes, i, v);
      ws.tb[off(v, lo) >> sh]++;
    }
    B_out = B; s_out = s; sh_out = sh; cells_out = cells;
  }

  // Finishes the sampled-CDF scatter from an already populated sample histogram (ws.tb / sample_bytes).
  template <class SrcStorage, class DstStorage>
  void scatter_sampled(const SrcStorage* src, DstStorage* dst, size_t m, T lo, T hi, int depth,
                       size_t B, size_t s, int sh, size_t cells) {
    u32* TB = ws.tb;
    size_t c_first = 0;
    while (c_first < cells && TB[c_first] == 0) c_first++;
    size_t c_last = cells - 1;
    while (c_last > c_first && TB[c_last] == 0) c_last--;

    const u32 q_thresh = (u32)(s >> 6);  // ~1.56% tail on each side
    size_t c_qlo = c_first, c_qhi = c_last;
    {
      u32 acc = 0;
      for (size_t c = c_first; c <= c_last; c++) {
        acc += TB[c];
        if (acc > q_thresh) { c_qlo = c; break; }
      }
      acc = 0;
      for (size_t c = c_last; ; c--) {
        acc += TB[c];
        if (acc > q_thresh) { c_qhi = c; break; }
        if (c == c_first) break;
      }
    }

    if ((c_qhi - c_qlo) < (cells >> 2) && B >= 4) {
      T inner_lo = hi, inner_hi = lo;
      size_t inner_s = 0;
      for (size_t i = 0; i < s; i++) {
        T v = load_packed<T>(ws.sample_bytes, i);
        size_t c = (size_t)(off(v, lo) >> sh);
        if (c >= c_qlo && c <= c_qhi) {
          if (v < inner_lo) inner_lo = v;
          if (v > inner_hi) inner_hi = v;
          store_packed<T>(ws.sample_bytes, inner_s++, v);
        }
      }
      if (inner_s >= 16 && inner_lo < inner_hi) {
        const u64 srange = off(inner_hi, inner_lo);
        const int sL = 64 - __builtin_clzll(srange);
        const int lg = 64 - __builtin_clzll((u64)m);
        int mbits = lg - 2;
        if (mbits < 6) mbits = 6;
        if (mbits > 16) mbits = 16;
        const int ssh = sL > mbits ? sL - mbits : 0;
        const size_t scells = (size_t)(srange >> ssh) + 1;
        memset(TB, 0, (scells + 1) * sizeof(u32));
        for (size_t i = 0; i < inner_s; i++) {
          TB[off(load_packed<T>(ws.sample_bytes, i), inner_lo) >> ssh]++;
        }
        const size_t innerB = B - 2;
        const u64 inv = ((u64)innerB << 32) / inner_s;
        u32 cum = 0;
        for (size_t c = 0; c < scells; c++) {
          u32 cnt = TB[c];
          TB[c] = 1u + (u32)(((u64)cum * inv) >> 32);
          cum += cnt;
        }
        TB[scells] = (u32)(B - 1);
        const u64 smask = ssh ? ((1ull << ssh) - 1) : 0;
        const u32 Bhi = (u32)(B - 1);
        const u32 Binner_max = (u32)(B - 2);
        const u32* TBR = TB;
        scatter_with_buckets(src, dst, m, B, depth, [&](T key) -> u32 {
          if (key < inner_lo) return 0;
          if (key > inner_hi) return Bhi;
          return interp_cdf_bucket(TBR, off(key, inner_lo), ssh, smask, Binner_max);
        });
        return;
      }
    }

    const u32 b_lo = (c_first > 0 && B >= 3) ? 1u : 0u;
    const u32 b_hi = (c_last + 1 < cells && B >= 3 + b_lo) ? (u32)(B - 1) : (u32)B;
    const u64 spanB = (u64)(b_hi - b_lo);
    const u64 inv = (spanB << 32) / s;
    u32 cum = 0;
    for (size_t c = 0; c < cells; c++) {
      u32 cnt = TB[c];
      if (c < c_first) TB[c] = 0;
      else if (c > c_last) TB[c] = b_hi;
      else TB[c] = b_lo + (u32)(((u64)cum * inv) >> 32);
      cum += cnt;
    }
    TB[cells] = (u32)B;
    const u64 mask = sh ? ((1ull << sh) - 1) : 0;
    const u32 Bm1 = (u32)(B - 1);
    const u32* TBR = TB;
    scatter_with_buckets(src, dst, m, B, depth, [&](T key) -> u32 {
      return interp_cdf_bucket(TBR, off(key, lo), sh, mask, Bm1);
    });
  }

  template <class SrcStorage, class DstStorage>
  size_t partition(const SrcStorage* src, DstStorage* dst, size_t m, T lo, T hi, int depth,
                   bool& did_mode_split, T& mode_key) {
    did_mode_split = false;
    const u64 range = off(hi, lo);

    if (m > MODEL_N) {
      size_t B = 0, s = 0, cells = 0;
      int sh = 0;
      build_sample_hist(src, m, lo, range, depth, B, s, sh, cells);
      if (find_dominant_mode(s, mode_key)) {
        did_mode_split = true;
        return 0;
      }
      scatter_sampled(src, dst, m, lo, hi, depth, B, s, sh, cells);
      return B;
    }

    // ---------- exact histogram, merged into equal-mass buckets ----------
    const int L = 64 - __builtin_clzll(range);
    const int lg = 64 - __builtin_clzll((u64)m);
    int cbits = lg + CDFSORT_CBITS_DELTA;
    if (cbits < 4) cbits = 4;
    if (cbits > 16) cbits = 16;
    const int sh = L > cbits ? L - cbits : 0;
    const size_t cells = (size_t)(range >> sh) + 1;
    memset(ws.tb, 0, cells * sizeof(u32));
    for (size_t i = 0; i < m; i++) ws.tb[off(load_key<T>(src, i), lo) >> sh]++;
    size_t B = m / CDFSORT_TARGET;
    if (B > BMAX_EXACT) B = BMAX_EXACT;
    if (B < 2) B = 2;
    const u64 inv = (((u64)B << 32) + m - 1) / m;
    u32* st = ws.start[depth];
    memset(st, 0, (B + 2) * sizeof(u32));
    u32 cum = 0;
    for (size_t c = 0; c < cells; c++) {
      u32 b = (u32)(((u64)cum * inv) >> 32);
      if (b >= B) b = (u32)(B - 1);
      if (b == 0 && cum > 0) b = 1;  // never merge cell 0 (lo) with higher cells
      ws.map[c] = (u16)b;
      u32 cnt = ws.tb[c];
      st[b + 1] += cnt;
      cum += cnt;
    }
    for (size_t k = 0; k < B; k++) st[k + 1] += st[k];
    memcpy(ws.pos, st, B * sizeof(u32));
    const u16* M = ws.map;
    for (size_t i = 0; i < m; i++) {
      T x = load_key<T>(src, i);
      store_key<T>(dst, ws.pos[M[off(x, lo) >> sh]]++, x);
    }
    return B;
  }

  // Fast 16-prefix probe + full scan returning 1 (ascending), -1 (descending), or 0 (mixed).
  template <class Storage>
  static inline int check_monotone_run(const Storage* a, size_t m) {
    if (m < 128) return 0;
    bool maybe_asc = true, maybe_dsc = true;
    T prev = load_key<T>(a, 0);
    for (size_t i = 1; i < 16; i++) {
      T cur = load_key<T>(a, i);
      maybe_asc &= !(cur < prev);
      maybe_dsc &= !(prev < cur);
      if (!(maybe_asc | maybe_dsc)) return 0;
      prev = cur;
    }
    size_t desc = 0, asc = 0;
    for (size_t i = 1; i < m; i++) {
      T a0 = load_key<T>(a, i - 1), a1 = load_key<T>(a, i);
      desc += (a0 > a1);
      asc += (a0 < a1);
    }
    if (desc == 0) return 1;
    if (asc == 0) return -1;
    return 0;
  }

  template <class SrcStorage, class DstStorage>
  void to_dst(SrcStorage* src, DstStorage* dst, size_t m, int depth) {
    if (m <= INS_N) { ins_to<T>(src, dst, m); return; }
    int mono = check_monotone_run(src, m);
    if (mono == 1) { memcpy(dst, src, m * sizeof(T)); return; }
    if (mono == -1) {
      for (size_t i = 0; i < m; i++) store_key<T>(dst, i, load_key<T>(src, m - 1 - i));
      return;
    }
    T lo, hi;
    minmax<T>(src, m, lo, hi);
    if (lo == hi) { fill_keys<T>(dst, m, lo); return; }
    const u64 range = off(hi, lo);
    if (range < COUNT_MAX) { small_range_sort(src, dst, m, lo, range); return; }
    if (depth >= MAXD) { memcpy(dst, src, m * sizeof(T)); std_sort_storage<T>(dst, m); return; }

    bool did_mode = false;
    T mode_key{};
    const size_t B = partition(src, dst, m, lo, hi, depth, did_mode, mode_key);
    if (did_mode) {
      size_t c_lt = 0, c_eq = 0;
      three_way_split(src, dst, dst, m, mode_key, c_lt, c_eq);
      if (c_lt > 0) in_place(dst, src, c_lt, depth + 1);
      const size_t gt_off = c_lt + c_eq, gt_len = m - gt_off;
      if (gt_len > 0) in_place(dst + gt_off, src + gt_off, gt_len, depth + 1);
      return;
    }

    const u32* st = ws.start[depth];
    for (size_t k = 0; k < B; k++) {
      size_t s0 = st[k], len = st[k + 1] - s0;
      if (len == 0) continue;
      if (len == m) { std_sort_storage<T>(dst, m); return; }
      if (len <= INS_N) ins_sort<T>(dst + s0, len);
      else in_place(dst + s0, src + s0, len, depth + 1);
    }
  }

  template <class AStorage, class TmpStorage>
  void in_place(AStorage* a, TmpStorage* tmp, size_t m, int depth) {
    if (m <= INS_N) { ins_sort<T>(a, m); return; }
    int mono = check_monotone_run(a, m);
    if (mono == 1) return;
    if (mono == -1) { reverse_storage<T>(a, m); return; }
    T lo, hi;
    minmax<T>(a, m, lo, hi);
    if (lo == hi) return;
    const u64 range = off(hi, lo);
    if (range < COUNT_MAX) { small_range_sort(a, a, m, lo, range); return; }
    if (depth >= MAXD) { std_sort_storage<T>(a, m); return; }

    bool did_mode = false;
    T mode_key{};
    const size_t B = partition(a, tmp, m, lo, hi, depth, did_mode, mode_key);
    if (did_mode) {
      size_t c_lt = 0, c_eq = 0;
      three_way_split(a, tmp, a, m, mode_key, c_lt, c_eq);
      if (c_lt > 0) to_dst(tmp, a, c_lt, depth + 1);
      const size_t gt_off = c_lt + c_eq, gt_len = m - gt_off;
      if (gt_len > 0) to_dst(tmp + gt_off, a + gt_off, gt_len, depth + 1);
      return;
    }

    const u32* st = ws.start[depth];
    for (size_t k = 0; k < B; k++) {
      size_t s0 = st[k], len = st[k + 1] - s0;
      if (len == 0) continue;
      if (len == m) { memcpy(a, tmp, m * sizeof(T)); std_sort_storage<T>(a, m); return; }
      if (len <= INS_N) ins_to<T>(tmp + s0, a + s0, len);
      else to_dst(tmp + s0, a + s0, len, depth + 1);
    }
  }

  // Root entry point: delays ScratchLease allocation until dominant-mode sampling finishes,
  // so mode-heavy inputs (e.g. 95% duplicates) allocate only O(lt + gt) scratch instead of O(n).
  template <class Storage>
  void sort_root(Storage* a, size_t n, T lo, T hi) {
    if (lo == hi) return;
    const u64 range = off(hi, lo);
    if (range < COUNT_MAX) { small_range_sort(a, a, n, lo, range); return; }

    ws.base_seed = runtime_seed(a, n);
    if (n > MODEL_N) {
      size_t B = 0, s = 0, cells = 0;
      int sh = 0;
      build_sample_hist(a, n, lo, range, 0, B, s, sh, cells);
      T mode_key{};
      if (find_dominant_mode(s, mode_key)) {
        size_t lt = 0, eq = 0;
        for (size_t i = 0; i < n; i++) {
          T x = load_key<T>(a, i);
          lt += (x < mode_key);
          eq += (x == mode_key);
        }
        const size_t gt = n - lt - eq;
        const size_t compact_n = lt + gt;
        if (compact_n > 0) {
          ScratchLease<T> lease(ws, compact_n);
          size_t p0 = 0, p2 = lt;
          for (size_t i = 0; i < n; i++) {
            T x = load_key<T>(a, i);
            if (x < mode_key) lease.p[p0++] = x;
            else if (x > mode_key) lease.p[p2++] = x;
          }
          fill_keys<T>(a + lt, eq, mode_key);
          if (lt > 0) to_dst(lease.p, a, lt, 1);
          if (gt > 0) to_dst(lease.p + lt, a + lt + eq, gt, 1);
        }
        return;
      }

      ScratchLease<T> lease(ws, n);
      scatter_sampled(a, lease.p, n, lo, hi, 0, B, s, sh, cells);
      const u32* st = ws.start[0];
      for (size_t k = 0; k < B; k++) {
        size_t s0 = st[k], len = st[k + 1] - s0;
        if (len == 0) continue;
        if (len == n) { memcpy(a, lease.p, n * sizeof(T)); std_sort_storage<T>(a, n); return; }
        if (len <= INS_N) ins_to<T>(lease.p + s0, a + s0, len);
        else to_dst(lease.p + s0, a + s0, len, 1);
      }
      return;
    }

    ScratchLease<T> lease(ws, n);
    in_place(a, lease.p, n, 0);
  }
};

template <class T, class Storage>
static bool globally_ordered(const Storage* a, size_t n, bool ascending) {
  const size_t K = 256;
  const size_t step = n / K;  // n > 256 here, so step >= 1
  size_t bad = 0;
  T prev = load_key<T>(a, (size_t)(splitmix64(0) % step));
  for (size_t k = 1; k < K; k++) {
    size_t idx = k * step + (size_t)(splitmix64((u64)k) % step);
    T v = load_key<T>(a, idx);
    bad += ascending ? (v < prev) : (v > prev);
    prev = v;
  }
  return bad <= K / 16;
}

template <class T, class Storage>
static size_t upper_bound_storage(const Storage* a, size_t lo, size_t hi, T val) {
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (load_key<T>(a, mid) <= val) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

template <class T, class Storage>
static size_t lower_bound_storage(const Storage* a, size_t lo, size_t hi, T val) {
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (load_key<T>(a, mid) < val) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

template <class T, class Storage>
static void sort_core(Storage* a, size_t n, Workspace& ws);

// Run-adaptive path for nearly-sorted / nearly-reversed inputs (sorts only the unsorted slice
// and merges once; reuses ws.sample_bytes for <= SAMPLE_CAP tails so small repairs allocate 0 heap).
template <class T, class Storage>
static bool try_nearly_ordered(Storage* a, size_t n, size_t descents, size_t ascents, Workspace& ws) {
  const size_t lim = n / CDFSORT_NEARLY;
  if (descents < lim && globally_ordered<T>(a, n, true)) {
    // Sorted prefix + unsorted tail, or unsorted head + sorted suffix.
  } else if (ascents < lim && globally_ordered<T>(a, n, false)) {
    reverse_storage<T>(a, n);
    descents = ascents;
  } else {
    return false;
  }

  size_t first_inv = 1;
  while (first_inv < n && !(load_key<T>(a, first_inv - 1) > load_key<T>(a, first_inv))) first_inv++;
  if (first_inv >= n) return true;

  if (first_inv >= n / 2) {
    const size_t len2 = n - first_inv;
    sort_core<T>(a + first_inv, len2, ws);
    const T min_tail = load_key<T>(a, first_inv);
    if (!(load_key<T>(a, first_inv - 1) > min_tail)) return true;
    const size_t p = upper_bound_storage<T>(a, 0, first_inv, min_tail);
    auto merge_tail = [&](const unsigned char* buf) {
      size_t i = first_inv, j = len2, k = n;
      while (j > 0) {
        T bv = load_packed<T>(buf, j - 1);
        if (i > p && load_key<T>(a, i - 1) > bv) {
          store_key<T>(a, --k, load_key<T>(a, --i));
        } else {
          store_key<T>(a, --k, bv);
          j--;
        }
      }
    };
    if (len2 <= Workspace::SAMPLE_CAP) {
      memcpy(ws.sample_bytes, a + first_inv, len2 * sizeof(T));
      merge_tail(ws.sample_bytes);
    } else {
      ScratchLease<T> lease(ws, len2);
      memcpy(lease.p, a + first_inv, len2 * sizeof(T));
      merge_tail(reinterpret_cast<const unsigned char*>(lease.p));
    }
    return true;
  }

  size_t last_inv = n;
  while (last_inv > 1 && !(load_key<T>(a, last_inv - 2) > load_key<T>(a, last_inv - 1))) last_inv--;
  const size_t suf = last_inv - 1;
  if (suf == 0) return true;
  if (suf <= n / 2) {
    sort_core<T>(a, suf, ws);
    const T max_head = load_key<T>(a, suf - 1);
    if (!(max_head > load_key<T>(a, suf))) return true;
    const size_t q = lower_bound_storage<T>(a, suf, n, max_head);
    auto merge_head = [&](const unsigned char* buf) {
      size_t i = 0, j = suf, k = 0;
      while (i < suf) {
        T bv = load_packed<T>(buf, i);
        if (j < q && load_key<T>(a, j) < bv) {
          store_key<T>(a, k++, load_key<T>(a, j++));
        } else {
          store_key<T>(a, k++, bv);
          i++;
        }
      }
    };
    if (suf <= Workspace::SAMPLE_CAP) {
      memcpy(ws.sample_bytes, a, suf * sizeof(T));
      merge_head(ws.sample_bytes);
    } else {
      ScratchLease<T> lease(ws, suf);
      memcpy(lease.p, a, suf * sizeof(T));
      merge_head(reinterpret_cast<const unsigned char*>(lease.p));
    }
    return true;
  }

  const size_t max_bad_raw = descents * 2 + 64;
  const size_t max_bad = max_bad_raw < (n / 16) ? max_bad_raw : (n / 16);
  Scratch<T> bad_buf(max_bad);  // independent of ws.tls_scratch so recursive sort_core never aliases
  T* bad = bad_buf.p;
  size_t keep = 1, nbad = 0;
  T last = load_key<T>(a, 0);

  auto restore_perm = [&](size_t i) {
    if (i < n && keep < i) memmove(a + keep, a + i, (n - i) * sizeof(T));
    memcpy(a + keep + (n - i), bad, nbad * sizeof(T));
  };

  for (size_t i = 1; i < n; i++) {
    T x = load_key<T>(a, i);
    if (!(x < last)) {
      store_key<T>(a, keep++, x);
      last = x;
      continue;
    }
    // Check up to 4 steps back to distinguish 1..4 high outliers from a low outlier.
    size_t k2 = keep;
    while (k2 > 0 && keep - k2 < 4 && x < load_key<T>(a, k2 - 1)) k2--;
    if (k2 < keep && (k2 == 0 || !(x < load_key<T>(a, k2 - 1)))) {
      const size_t popped = keep - k2;
      if (nbad + popped > max_bad) { restore_perm(i); return false; }
      for (size_t r = keep; r > k2; r--) bad[nbad++] = load_key<T>(a, r - 1);
      keep = k2;
      store_key<T>(a, keep++, x);
      last = x;
    } else {
      if (nbad == max_bad) { restore_perm(i); return false; }
      bad[nbad++] = x;
    }
  }
  if (nbad == 0) return true;
  sort_core<T>(bad, nbad, ws);
  const T min_bad = bad[0];
  const size_t p = upper_bound_storage<T>(a, 0, keep, min_bad);
  size_t i = keep, j = nbad, k = n;
  while (j > 0) {
    if (i > p && load_key<T>(a, i - 1) > bad[j - 1]) {
      store_key<T>(a, --k, load_key<T>(a, --i));
    } else {
      store_key<T>(a, --k, bad[--j]);
    }
  }
  return true;
}

template <class T, class Storage>
static void sort_core(Storage* a, size_t n, Workspace& ws) {
  if (n < 2) return;
  if (n <= 256 || n > 0xFFFFFFFFull) { std_sort_storage<T>(a, n); return; }
  // Two simple loops vectorize cleanly; fusing minmax breaks vectorization.
  size_t descents = 0, ascents = 0;
  for (size_t i = 1; i < n; i++) {
    T prev = load_key<T>(a, i - 1), cur = load_key<T>(a, i);
    descents += (prev > cur);
    ascents += (prev < cur);
  }
  if (descents == 0) return;
  if (ascents == 0) { reverse_storage<T>(a, n); return; }
  if (try_nearly_ordered<T>(a, n, descents, ascents, ws)) return;
  T lo, hi;
  minmax<T>(a, n, lo, hi);
  Sorter<T>(ws).sort_root(a, n, lo, hi);
}

template <class T, class Storage = T>
static void sort_t(Storage* a, size_t n) {
  if (n < 2) return;
  if (n <= 256 || n > 0xFFFFFFFFull) { std_sort_storage<T>(a, n); return; }
  sort_core<T>(a, n, thread_workspace());
}

// ---- order-preserving float <-> unsigned mappings (strict-aliasing-safe, IEEE totalOrder) ----
static inline u64 f64_to_u64(double x) {
  u64 u; memcpy(&u, &x, 8);
  return u ^ ((u64)((int64_t)u >> 63) | 0x8000000000000000ull);
}
static inline u32 f32_to_u32(float x) {
  u32 u; memcpy(&u, &x, 4);
  return u ^ ((u32)((int32_t)u >> 31) | 0x80000000u);
}

template <class F, class U, U (*ToU)(F)>
static inline void fwd_float(F* a, size_t n) {
  for (size_t i = 0; i < n; i++) {
    U u = ToU(a[i]);
    memcpy(&a[i], &u, sizeof(U));
  }
}

template <class F, class U, U (*ToU)(F)>
static inline void fwd_float_minmax(F* a, size_t n, U& lo, U& hi) {
  U l = ToU(a[0]), h = l;
  memcpy(&a[0], &l, sizeof(U));
  for (size_t i = 1; i < n; i++) {
    U u = ToU(a[i]);
    memcpy(&a[i], &u, sizeof(U));
    l = u < l ? u : l;
    h = u > h ? u : h;
  }
  lo = l; hi = h;
}

template <class F, class U>
static inline void inv_float(F* a, size_t n) {
  constexpr int TOP = (int)(sizeof(U) * 8 - 1);
  constexpr U SIGN = U(1) << TOP;
  for (size_t i = 0; i < n; i++) {
    U u; memcpy(&u, &a[i], sizeof(U));
    u ^= ((u >> TOP) - U(1)) | SIGN;
    memcpy(&a[i], &u, sizeof(U));
  }
}

static inline void fwd_f64(double* a, size_t n) { fwd_float<double, u64, f64_to_u64>(a, n); }
static inline void inv_f64(double* a, size_t n) { inv_float<double, u64>(a, n); }
static inline void fwd_f32(float* a, size_t n) { fwd_float<float, u32, f32_to_u32>(a, n); }
static inline void inv_f32(float* a, size_t n) { inv_float<float, u32>(a, n); }

// Vectorizable presorted/reversed scan for floats; fuses minmax into forward bit-transform.
template <class F, class U, U (*ToU)(F)>
static void sort_float(F* a, size_t n) {
  if (n < 2) return;
  size_t descents = 0, ascents = 0;
  for (size_t i = 1; i < n; i++) {
    U prev = ToU(a[i - 1]), cur = ToU(a[i]);
    descents += (prev > cur);
    ascents += (prev < cur);
  }
  if (descents == 0) return;
  if (ascents == 0) { reverse_storage<U>(a, n); return; }
  if (n <= 256 || n > 0xFFFFFFFFull) {
    fwd_float<F, U, ToU>(a, n);
    std_sort_storage<U>(a, n);
    inv_float<F, U>(a, n);
    return;
  }
  U lo = 0, hi = 0;
  fwd_float_minmax<F, U, ToU>(a, n, lo, hi);
  Workspace& ws = thread_workspace();
  if (!try_nearly_ordered<U>(a, n, descents, ascents, ws)) {
    Sorter<U>(ws).sort_root(a, n, lo, hi);
  }
  inv_float<F, U>(a, n);
}

}  // namespace detail

inline void sort(uint64_t* a, size_t n) { detail::sort_t<uint64_t>(a, n); }
inline void sort(uint32_t* a, size_t n) { detail::sort_t<uint32_t>(a, n); }
inline void sort(int64_t* a, size_t n) { detail::sort_t<int64_t>(a, n); }
inline void sort(int32_t* a, size_t n) { detail::sort_t<int32_t>(a, n); }
inline void sort(double* a, size_t n) { detail::sort_float<double, uint64_t, detail::f64_to_u64>(a, n); }
inline void sort(float* a, size_t n) { detail::sort_float<float, uint32_t, detail::f32_to_u32>(a, n); }

// Releases the calling thread's cached workspace & scratch buffer back to the OS.
inline void release_scratch() { detail::thread_workspace_ptr().reset(); }

}  // namespace cdfsort

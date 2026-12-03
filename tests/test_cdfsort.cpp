// Correctness, fuzz, adversarial, and IEEE-754 totalOrder test suite for cdfsort.
#include "cdfsort.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <random>
#include <type_traits>
#include <vector>

using namespace std;

static uint64_t dbl_total_order_key(double x) {
  uint64_t u;
  memcpy(&u, &x, 8);
  return u ^ ((uint64_t)((int64_t)u >> 63) | 0x8000000000000000ull);
}

static uint32_t flt_total_order_key(float x) {
  uint32_t u;
  memcpy(&u, &x, 4);
  return u ^ ((uint32_t)((int32_t)u >> 31) | 0x80000000u);
}

static bool test_float_total_order() {
  mt19937_64 g(999);
  const vector<uint64_t> sp64 = {
    0xFFF8000000000001ull, // -qNaN payload 1
    0xFFF8000000000000ull, // -qNaN
    0xFFF0000000000001ull, // -sNaN
    0xFFF0000000000000ull, // -inf
    0xFFEFFFFFFFFFFFFFull, // -DBL_MAX
    0x8000000000000001ull, // -denorm_min
    0x8000000000000000ull, // -0.0
    0x0000000000000000ull, // +0.0
    0x0000000000000001ull, // +denorm_min
    0x7FEFFFFFFFFFFFFFull, // +DBL_MAX
    0x7FF0000000000000ull, // +inf
    0x7FF0000000000001ull, // +sNaN
    0x7FF8000000000000ull, // +qNaN
    0x7FF8000000000001ull, // +qNaN payload 1
  };
  for (size_t n : {size_t(0), size_t(1), size_t(2), size_t(31), size_t(256), size_t(257), size_t(5000), size_t(70000)}) {
    vector<double> v(n);
    for (size_t i = 0; i < n; i++) {
      uint64_t b = (g() % 3 == 0) ? sp64[g() % sp64.size()] : g();
      memcpy(&v[i], &b, 8);
    }
    vector<uint64_t> ref(n);
    for (size_t i = 0; i < n; i++) ref[i] = dbl_total_order_key(v[i]);
    sort(ref.begin(), ref.end());
    cdfsort::sort(v.data(), v.size());
    for (size_t i = 0; i < n; i++) {
      if (dbl_total_order_key(v[i]) != ref[i]) {
        printf("FAIL double totalOrder n=%zu idx=%zu\n", n, i);
        return false;
      }
    }
  }

  // Reversed special-values array
  {
    vector<double> v(2000);
    for (size_t i = 0; i < v.size(); i++) {
      uint64_t b = sp64[i * sp64.size() / v.size()];
      memcpy(&v[i], &b, 8);
    }
    reverse(v.begin(), v.end());
    vector<uint64_t> ref(v.size());
    for (size_t i = 0; i < v.size(); i++) ref[i] = dbl_total_order_key(v[i]);
    sort(ref.begin(), ref.end());
    cdfsort::sort(v.data(), v.size());
    for (size_t i = 0; i < v.size(); i++) {
      if (dbl_total_order_key(v[i]) != ref[i]) {
        printf("FAIL double reversed totalOrder idx=%zu\n", i);
        return false;
      }
    }
  }

  const vector<uint32_t> sp32 = {
    0xFFC00001u, 0xFFC00000u, 0xFF800001u, 0xFF800000u, 0x80000001u, 0x80000000u,
    0x00000000u, 0x00000001u, 0x7F800000u, 0x7F800001u, 0x7FC00000u, 0x7FC00001u
  };
  for (size_t n : {size_t(0), size_t(1), size_t(256), size_t(257), size_t(70000)}) {
    vector<float> v(n);
    for (size_t i = 0; i < n; i++) {
      uint32_t b = (g() % 3 == 0) ? sp32[g() % sp32.size()] : (uint32_t)g();
      memcpy(&v[i], &b, 4);
    }
    vector<uint32_t> ref(n);
    for (size_t i = 0; i < n; i++) ref[i] = flt_total_order_key(v[i]);
    sort(ref.begin(), ref.end());
    cdfsort::sort(v.data(), v.size());
    for (size_t i = 0; i < n; i++) {
      if (flt_total_order_key(v[i]) != ref[i]) {
        printf("FAIL float totalOrder n=%zu idx=%zu\n", n, i);
        return false;
      }
    }
  }
  return true;
}

template <class T>
T rand_bits(mt19937_64& g) {
  if constexpr (is_floating_point_v<T>) {
    for (;;) {
      T d;
      if constexpr (sizeof(T) == 8) { uint64_t u = g(); memcpy(&d, &u, 8); }
      else { uint32_t u = (uint32_t)g(); memcpy(&d, &u, 4); }
      if (isfinite(d)) return d;
    }
  } else {
    return (T)g();
  }
}

template <class T>
vector<T> gen(int pat, size_t n, mt19937_64& g) {
  vector<T> v(n);
  const T lo = numeric_limits<T>::lowest(), hi = numeric_limits<T>::max();
  int bits = (int)(sizeof(T) * 8);
  switch (pat) {
    case 0: for (auto& x : v) x = rand_bits<T>(g); break;
    case 1: { int k = 1 + (int)(g() % 20); T base = (T)(int)(g() % 1000); for (auto& x : v) x = base + (T)(g() % (1u << k)); break; }
    case 2: { T pool[6] = {lo, hi, (T)0, (T)1, (T)(is_signed_v<T> ? -1 : 2), (T)0}; for (auto& x : v) x = (g() % 4 == 0) ? rand_bits<T>(g) : pool[g() % 6]; break; }
    case 3: { T c = rand_bits<T>(g); for (auto& x : v) x = c; break; }
    case 4: { T a = rand_bits<T>(g), b = rand_bits<T>(g); for (auto& x : v) x = (g() & 1) ? a : b; break; }
    case 5: for (auto& x : v) x = rand_bits<T>(g); sort(v.begin(), v.end()); break;
    case 6: for (auto& x : v) x = rand_bits<T>(g); sort(v.begin(), v.end(), greater<T>()); break;
    case 7: { size_t p = 2 + g() % 5000; for (size_t i = 0; i < n; i++) v[i] = (T)(i % p) * (T)3; break; }
    case 8: {
      for (auto& x : v) {
        if constexpr (is_floating_point_v<T>) { x = ldexp((T)1.0, (int)(g() % 160) - 80) * ((g() & 1) ? 1 : -1); }
        else { int e = (int)(g() % (bits - 1)); x = (T)((make_unsigned_t<T>)1 << e); if (is_signed_v<T> && (g() & 1)) x = (T)(-x); }
      }
      break;
    }
    case 9: { T c[5]; for (auto& x : c) x = rand_bits<T>(g); for (auto& x : v) x = c[g() % 5] + (T)(int)(g() % 50); break; }
    case 10: { int k = 2 + (int)(g() % 49); vector<T> d(k); for (auto& x : d) x = rand_bits<T>(g); for (auto& x : v) x = d[g() % k]; break; }
    case 11: { for (size_t i = 0; i < n; i++) v[i] = (T)(i * 3); if (n) for (size_t k = 0; k < n / 100 + 1; k++) swap(v[g() % n], v[g() % n]); break; }
    case 12: { for (auto& x : v) x = (T)((int64_t)(g() % 2000001) - 1000000); break; }
    case 13: {
      if constexpr (is_floating_point_v<T>) {
        T pool[6] = {(T)0.0, -(T)0.0, numeric_limits<T>::denorm_min(), -numeric_limits<T>::denorm_min(), numeric_limits<T>::infinity(), -numeric_limits<T>::infinity()};
        for (auto& x : v) x = pool[g() % 6];
      } else {
        // Two-sided outlier sandwich
        for (size_t i = 0; i < n; i++) {
          uint64_t r = g() % 100;
          if (r == 0) v[i] = lo;
          else if (r == 1) v[i] = hi;
          else v[i] = (T)(g() % 10000);
        }
      }
      break;
    }
    case 14: {
      // Nearly reversed with heavy duplicates
      for (size_t i = 0; i < n; i++) v[i] = (T)((n - i) / 4);
      if (n) for (size_t k = 0; k < n / 200 + 1; k++) swap(v[g() % n], v[g() % n]);
      break;
    }
    case 15: {
      // random_s95 shape: 95% sorted prefix + 5% wide random tail
      for (size_t i = 0; i < n; i++) v[i] = rand_bits<T>(g);
      size_t pref = (n * 95) / 100;
      sort(v.begin(), v.begin() + pref);
      break;
    }
    case 16: {
      // random_p5 shape: 95% identical constant + 5% wide randoms
      T dom = is_floating_point_v<T> ? (T)0.0 : lo;
      for (size_t i = 0; i < n; i++) v[i] = ((g() % 20) == 0) ? rand_bits<T>(g) : dom;
      break;
    }
    case 17: {
      // Mid-range dominant mode (~45%) + ~25% below mode + ~30% above mode
      for (size_t i = 0; i < n; i++) {
        uint64_t r = g() % 100;
        if constexpr (is_unsigned_v<T>) {
          if (r < 45) v[i] = (T)1000000u;
          else if (r < 70) v[i] = (T)(g() % 999999u);
          else v[i] = (T)(1000001u + (g() % 1000000u));
        } else {
          if (r < 45) v[i] = (T)0;
          else if (r < 70) v[i] = (T)(-1 - (int64_t)(g() % 500000));
          else v[i] = (T)(1 + (g() % 500000));
        }
      }
      break;
    }
    case 18: {
      // Small range < 4096 crossing 0 (exercises small_range_sort)
      for (size_t i = 0; i < n; i++) {
        if constexpr (is_unsigned_v<T>) v[i] = (T)(g() % 4095);
        else v[i] = (T)((int64_t)(g() % 4095) - 2047);
      }
      break;
    }
    case 19: {
      // N(0, 1) normal bell curve around 0.0 (scaled for integers)
      normal_distribution<double> nd(0.0, is_floating_point_v<T> ? 1.0 : 1e6);
      for (size_t i = 0; i < n; i++) {
        if constexpr (is_floating_point_v<T>) v[i] = (T)nd(g);
        else v[i] = (T)(int64_t)nd(g);
      }
      break;
    }
  }
  return v;
}

template <class T>
bool check(int pat, size_t n, mt19937_64& g, const char* tn) {
  vector<T> v = gen<T>(pat, n, g), ref = v, out = v;
  sort(ref.begin(), ref.end());
  cdfsort::sort(out.data(), out.size());
  bool ok = is_floating_point_v<T> ? ((out == ref) && is_sorted(out.begin(), out.end())) : (out == ref);
  if (!ok) printf("FAIL type=%s pattern=%d n=%zu\n", tn, pat, n);
  return ok;
}

template <class T>
static bool check_vec_exact(vector<T> v, const char* label) {
  if constexpr (is_same_v<T, double>) {
    vector<uint64_t> ref(v.size());
    for (size_t i = 0; i < v.size(); i++) ref[i] = dbl_total_order_key(v[i]);
    sort(ref.begin(), ref.end());
    cdfsort::sort(v.data(), v.size());
    for (size_t i = 0; i < v.size(); i++) {
      if (dbl_total_order_key(v[i]) != ref[i]) {
        printf("FAIL %s (f64) n=%zu idx=%zu\n", label, v.size(), i);
        return false;
      }
    }
    return true;
  } else if constexpr (is_same_v<T, float>) {
    vector<uint32_t> ref(v.size());
    for (size_t i = 0; i < v.size(); i++) ref[i] = flt_total_order_key(v[i]);
    sort(ref.begin(), ref.end());
    cdfsort::sort(v.data(), v.size());
    for (size_t i = 0; i < v.size(); i++) {
      if (flt_total_order_key(v[i]) != ref[i]) {
        printf("FAIL %s (f32) n=%zu idx=%zu\n", label, v.size(), i);
        return false;
      }
    }
    return true;
  } else {
    vector<T> ref = v;
    sort(ref.begin(), ref.end());
    cdfsort::sort(v.data(), v.size());
    if (v != ref) {
      printf("FAIL %s n=%zu\n", label, v.size());
      return false;
    }
    return true;
  }
}

static bool test_weakness_regressions() {
  mt19937_64 g(0xC0FFEECDFull);

  // 1. Nearly-ordered: 5% unsorted head + 95% sorted suffix, 95% sorted prefix + 5% tail,
  //    plus boundary around the n/16..n/20 run threshold and float signed zeros/NaNs.
  for (size_t n : {size_t(500), size_t(4096), size_t(65536), size_t(100000)}) {
    {
      vector<uint64_t> v(n);
      for (auto& x : v) x = g();
      size_t head = n / 20;
      sort(v.begin() + head, v.end());
      if (!check_vec_exact(v, "head5_sorted95_u64")) return false;
    }
    {
      vector<double> v(n);
      for (size_t i = 0; i < n; i++) {
        uint64_t u = (g() % 30 == 0) ? ((g() & 1) ? 0x8000000000000000ull : 0xFFF8000000000001ull) : g();
        memcpy(&v[i], &u, 8);
      }
      size_t pref = (n * 95) / 100;
      sort(v.begin(), v.begin() + pref, [](double a, double b) {
        return dbl_total_order_key(a) < dbl_total_order_key(b);
      });
      if (!check_vec_exact(v, "sorted95_tail5_specials_f64")) return false;
    }
    {
      vector<float> v(n);
      for (size_t i = 0; i < n; i++) {
        uint32_t u = (g() % 30 == 0) ? 0x80000000u : (uint32_t)g();
        memcpy(&v[i], &u, 4);
      }
      size_t head = n / 20;
      sort(v.begin() + head, v.end(), [](float a, float b) {
        return flt_total_order_key(a) < flt_total_order_key(b);
      });
      if (!check_vec_exact(v, "head5_sorted95_specials_f32")) return false;
    }
    {
      // Scattered ~n/128 swaps (falls in light-repair regime) & ~n/8 swaps (CDF regime)
      vector<int64_t> a(n), b(n);
      for (size_t i = 0; i < n; i++) { a[i] = (int64_t)i * 7 - 500000; b[i] = a[i]; }
      for (size_t k = 0; k < n / 128 + 1; k++) swap(a[g() % n], a[g() % n]);
      for (size_t k = 0; k < n / 8 + 1; k++) swap(b[g() % n], b[g() % n]);
      if (!check_vec_exact(a, "scattered_inv_128_i64")) return false;
      if (!check_vec_exact(b, "scattered_inv_8_i64")) return false;

      // Scattered ~1% swaps + adjacent 3-element high spike cluster + bailout perm preservation
      vector<uint64_t> c(n);
      for (size_t i = 0; i < n; i++) c[i] = i * 10ull;
      for (size_t k = 0; k < n / 100 + 1; k++) swap(c[g() % n], c[g() % n]);
      if (n > 20) { c[10] = 999999999ull; c[11] = 888888888ull; c[12] = 777777777ull; }
      if (!check_vec_exact(c, "scattered_1pct_spikes_u64")) return false;

      vector<uint64_t> d = c;
      reverse(d.begin(), d.end());
      if (!check_vec_exact(d, "reversed_1pct_spikes_u64")) return false;

      // Fixed 1000-element sorted runs (regression for periodic stride aliasing)
      vector<uint64_t> r1k(n);
      for (auto& x : r1k) x = g();
      for (size_t off = 0; off < n; off += 1000) sort(r1k.begin() + off, r1k.begin() + min(off + 1000, n));
      if (!check_vec_exact(r1k, "sorted_runs_1k_u64")) return false;

      // Interleaved ascending + descending runs (and heavy-tailed Pareto floats)
      vector<uint64_t> ilv(n);
      for (size_t i = 0; i < n; i++) ilv[i] = (i & 1) ? (n - 1 - i) : i;
      if (!check_vec_exact(ilv, "interleaved_asc_desc_u64")) return false;

      vector<double> par(n);
      for (size_t i = 0; i < n; i++) {
        double u = (double)((g() % 1000000000ull) + 1) / 1000000000.0;
        par[i] = 1.0 / (u * u);
      }
      if (!check_vec_exact(par, "pareto_heavy_f64")) return false;
    }
  }

  // 2. Dominant mode & 3-way split edge cases (dual-mode ties, extreme-value mode, -0.0 mode)
  for (size_t n : {size_t(1024), size_t(65536), size_t(200000)}) {
    {
      vector<uint64_t> v(n);
      for (size_t i = 0; i < n; i++) {
        uint64_t r = g() % 100;
        if (r < 36) v[i] = 111111111ull;
        else if (r < 72) v[i] = 999999999ull;
        else v[i] = g();
      }
      if (!check_vec_exact(v, "dual_36pct_modes_u64")) return false;
    }
    {
      vector<double> v(n);
      for (size_t i = 0; i < n; i++) {
        if ((g() % 20) != 0) v[i] = -0.0;
        else v[i] = ((g() & 1) ? 0.0 : (double)((int64_t)(g() % 10000) - 5000));
      }
      if (!check_vec_exact(v, "neg_zero_95pct_mode_f64")) return false;
    }
  }

  // 3. small_range_sort boundary (span == 4095 vs 4096) and unsigned high-end span
  for (uint64_t span : {uint64_t(1), uint64_t(4095), uint64_t(4096)}) {
    vector<uint64_t> v(20000);
    uint64_t base = numeric_limits<uint64_t>::max() - span;
    for (auto& x : v) x = base + (g() % (span + 1));
    if (!check_vec_exact(v, "high_u64_small_range_boundary")) return false;

    vector<int32_t> vi(20000);
    for (auto& x : vi) x = (int32_t)(-2048 + (int64_t)(g() % (span + 1)));
    if (!check_vec_exact(vi, "signed_i32_small_range_boundary")) return false;
  }

  // 4. Sequential TLS scratch reuse across fluctuating sizes (small -> large -> mid -> tiny)
  for (size_t n : {size_t(10000), size_t(262145), size_t(100000), size_t(700000), size_t(50000), size_t(262144), size_t(32)}) {
    vector<uint64_t> u(n);
    vector<double> d(n);
    normal_distribution<double> nd(0.0, 1.0);
    for (size_t i = 0; i < n; i++) { u[i] = g(); d[i] = nd(g); }
    if (!check_vec_exact(u, "tls_scratch_reuse_u64")) return false;
    if (!check_vec_exact(d, "tls_scratch_reuse_normal_f64")) return false;
  }
  cdfsort::release_scratch();
  {
    vector<uint64_t> u(50000);
    for (auto& x : u) x = g();
    if (!check_vec_exact(u, "post_release_scratch_u64")) return false;
  }
  cdfsort::release_scratch();
  return true;
}

int main(int argc, char** argv) {
  if (!test_float_total_order()) return 1;
  if (!test_weakness_regressions()) return 1;
  int trials = argc > 1 ? atoi(argv[1]) : 1500;
  size_t max_n = argc > 2 ? (size_t)strtoull(argv[2], nullptr, 10) : size_t(1000000);
  mt19937_64 g(2026);
  size_t fixed[] = {0, 1, 2, 3, 5, 31, 32, 33, 64, 65, 255, 256, 257, 258, 1000, 4096, 65535, 65536, 65537, 70000, 100000, 262144, 262145, 300000};
  long checks = 0;
  auto run_all = [&](int pat, size_t n) {
    bool ok = check<int64_t>(pat, n, g, "i64");
    ok &= check<uint64_t>(pat, n, g, "u64");
    ok &= check<int32_t>(pat, n, g, "i32");
    ok &= check<uint32_t>(pat, n, g, "u32");
    ok &= check<double>(pat, n, g, "f64");
    ok &= check<float>(pat, n, g, "f32");
    checks += 6;
    if (!ok) exit(1);
  };
  for (size_t n : fixed) if (n <= max_n) for (int pat = 0; pat <= 19; pat++) run_all(pat, n);
  for (int t = 0; t < trials; t++) {
    size_t n = (g() % 10 == 0) ? g() % std::min<size_t>(600000, max_n + 1) : g() % std::min<size_t>(5000, max_n + 1);
    run_all((int)(g() % 20), n);
  }
  if (max_n >= 1000000) for (int pat = 0; pat <= 19; pat++) run_all(pat, 1000000);
  printf("OK: IEEE-754 totalOrder + weakness regressions + %ld fuzz checks passed\n", checks);
  return 0;
}

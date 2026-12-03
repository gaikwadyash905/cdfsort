// Fair benchmark harness: std::sort vs uninitialized-hugepage LSD/MSD radix vs cdfsort.
// Usage: ./bench_cdfsort [size]   (default: 10000000)
#include "cdfsort.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace std;
typedef int64_t i64;
typedef uint64_t u64;
typedef uint32_t u32;

// Fair 11-bit LSD radix sort (same uninitialized Scratch + hugepages, inline sign flip on top pass).
static void fair_lsd11_i64(i64* a, size_t n) {
  if (n < 2) return;
  if (n <= 256) { sort(a, a + n); return; }
  const int BITS = 11, R = 1 << BITS;
  cdfsort::detail::Scratch<u64> scratch(n);
  u64 *src = reinterpret_cast<u64*>(a), *dst = scratch.p;
  size_t hist[6][R] = {};
  for (size_t i = 0; i < n; i++) {
    u64 v = src[i] ^ 0x8000000000000000ull;
    for (int p = 0; p < 6; p++) hist[p][(v >> (p * 11)) & (R - 1)]++;
  }
  for (int p = 0; p < 6; p++) {
    size_t* h = hist[p];
    bool trivial = false;
    for (int d = 0; d < R; d++) if (h[d] == n) { trivial = true; break; }
    if (trivial) continue;
    size_t sum = 0;
    for (int d = 0; d < R; d++) { size_t c = h[d]; h[d] = sum; sum += c; }
    int sh = p * 11;
    if (p == 5) {
      for (size_t i = 0; i < n; i++) { u64 v = src[i]; dst[h[((v >> 55) ^ 0x100) & (R - 1)]++] = v; }
    } else {
      for (size_t i = 0; i < n; i++) { u64 v = src[i]; dst[h[(v >> sh) & (R - 1)]++] = v; }
    }
    swap(src, dst);
  }
  if (src != reinterpret_cast<u64*>(a)) memcpy(a, src, n * sizeof(u64));
}

static void fair_lsd11_u32(u32* a, size_t n) {
  if (n < 2) return;
  if (n <= 256) { sort(a, a + n); return; }
  const int BITS = 11, R = 1 << BITS;
  cdfsort::detail::Scratch<u32> scratch(n);
  u32 *src = a, *dst = scratch.p;
  size_t hist[3][R] = {};
  for (size_t i = 0; i < n; i++) {
    u32 v = src[i];
    hist[0][v & (R - 1)]++;
    hist[1][(v >> 11) & (R - 1)]++;
    hist[2][(v >> 22) & (R - 1)]++;
  }
  for (int p = 0; p < 3; p++) {
    size_t* h = hist[p];
    bool trivial = false;
    for (int d = 0; d < R; d++) if (h[d] == n) { trivial = true; break; }
    if (trivial) continue;
    size_t sum = 0;
    for (int d = 0; d < R; d++) { size_t c = h[d]; h[d] = sum; sum += c; }
    int sh = p * 11;
    for (size_t i = 0; i < n; i++) { u32 v = src[i]; dst[h[(v >> sh) & (R - 1)]++] = v; }
    swap(src, dst);
  }
  if (src != a) memcpy(a, src, n * sizeof(u32));
}

static void fair_lsd11_f64(double* a, size_t n) {
  if (n < 2) return;
  if (n <= 256) { sort(a, a + n); return; }
  const int BITS = 11, R = 1 << BITS;
  cdfsort::detail::Scratch<u64> scratch(n);
  cdfsort::detail::fwd_f64(a, n);
  u64 *src = reinterpret_cast<u64*>(a), *dst = scratch.p;
  size_t hist[6][R] = {};
  for (size_t i = 0; i < n; i++) {
    u64 v = src[i];
    for (int p = 0; p < 6; p++) hist[p][(v >> (p * 11)) & (R - 1)]++;
  }
  for (int p = 0; p < 6; p++) {
    size_t* h = hist[p];
    bool trivial = false;
    for (int d = 0; d < R; d++) if (h[d] == n) { trivial = true; break; }
    if (trivial) continue;
    size_t sum = 0;
    for (int d = 0; d < R; d++) { size_t c = h[d]; h[d] = sum; sum += c; }
    int sh = p * 11;
    for (size_t i = 0; i < n; i++) { u64 v = src[i]; dst[h[(v >> sh) & (R - 1)]++] = v; }
    swap(src, dst);
  }
  if (src != reinterpret_cast<u64*>(a)) memcpy(a, src, n * sizeof(u64));
  cdfsort::detail::inv_f64(a, n);
}

// Fair 8-bit MSD radix sort (ping-pong with Scratch, insertion sort <= 32, presorted check).
static inline void ins_i64(i64* a, size_t n) {
  for (size_t i = 1; i < n; i++) { i64 v = a[i]; size_t j = i; while (j > 0 && a[j - 1] > v) { a[j] = a[j - 1]; j--; } a[j] = v; }
}
static inline void ins_to_i64(const i64* s, i64* d, size_t n) {
  if (!n) return;
  d[0] = s[0];
  for (size_t i = 1; i < n; i++) { i64 v = s[i]; size_t j = i; while (j > 0 && d[j - 1] > v) { d[j] = d[j - 1]; j--; } d[j] = v; }
}
static void msd8_rec(i64* src, i64* dst, size_t n, int shift, bool in_src) {
  if (n <= 32) { if (in_src) ins_i64(src, n); else ins_to_i64(src, dst, n); return; }
  if (shift < 0) { if (!in_src) memcpy(dst, src, n * sizeof(i64)); return; }
  u32 cnt[257] = {};
  if (shift == 56) for (size_t i = 0; i < n; i++) cnt[(((u64)src[i] >> 56) ^ 0x80) + 1]++;
  else for (size_t i = 0; i < n; i++) cnt[(((u64)src[i] >> shift) & 0xFF) + 1]++;
  for (int b = 1; b <= 256; b++) if (cnt[b] == n) { msd8_rec(src, dst, n, shift - 8, in_src); return; }
  for (int b = 1; b <= 256; b++) cnt[b] += cnt[b - 1];
  u32 pos[256];
  memcpy(pos, cnt, 256 * sizeof(u32));
  if (shift == 56) for (size_t i = 0; i < n; i++) { i64 v = src[i]; dst[pos[((u64)v >> 56) ^ 0x80]++] = v; }
  else for (size_t i = 0; i < n; i++) { i64 v = src[i]; dst[pos[((u64)v >> shift) & 0xFF]++] = v; }
  for (int b = 0; b < 256; b++) {
    u32 s0 = cnt[b], len = cnt[b + 1] - s0;
    if (!len) continue;
    if (len == 1) { if (in_src) src[s0] = dst[s0]; continue; }
    if (len <= 32) { if (in_src) ins_to_i64(dst + s0, src + s0, len); else ins_i64(dst + s0, len); }
    else msd8_rec(dst + s0, src + s0, len, shift - 8, !in_src);
  }
}
static void fair_msd8_i64(i64* a, size_t n) {
  if (n < 2) return;
  if (n <= 256) { sort(a, a + n); return; }
  size_t d = 0, u = 0;
  for (size_t i = 1; i < n; i++) { d += (a[i - 1] > a[i]); u += (a[i - 1] < a[i]); }
  if (!d) return;
  if (!u) { reverse(a, a + n); return; }
  cdfsort::detail::Scratch<i64> tmp(n);
  msd8_rec(a, tmp.p, n, 56, true);
}

static vector<i64> gen_i64(const string& kind, size_t n, mt19937_64& g) {
  vector<i64> v(n);
  if (kind == "uniform_64bit") for (auto& x : v) x = (i64)g();
  else if (kind == "timestamps_ns") { uniform_int_distribution<i64> d(0, 86400000000000LL); for (auto& x : v) x = 1764691200000000000LL + d(g); }
  else if (kind == "normal") { normal_distribution<double> d(0, 1e8); for (auto& x : v) x = (i64)d(g); }
  else if (kind == "zipf_1.2") { uniform_real_distribution<double> u(0, 1); for (auto& x : v) x = (i64)(pow(1.0 - u(g) * 0.99999, -1.0 / 1.2) * 10.0); }
  else if (kind == "outlier_sandwich") {
    for (size_t i = 0; i < n; i++) {
      u64 r = g() % 100;
      if (r == 0) v[i] = numeric_limits<i64>::min() + (i64)(g() % 1000);
      else if (r == 1) v[i] = numeric_limits<i64>::max() - (i64)(g() % 1000);
      else v[i] = 1000000000000000LL + (i64)(g() % 1000000);
    }
  } else if (kind == "heavy_50pct_zero") for (size_t i = 0; i < n; i++) v[i] = (g() & 1) ? 0 : (i64)g();
  else if (kind == "pipe_organ") { for (size_t i = 0; i < n / 2; i++) v[i] = (i64)i * 3; for (size_t i = n / 2; i < n; i++) v[i] = (i64)(n - i) * 3; }
  else if (kind == "near_rev_dups") { for (size_t i = 0; i < n; i++) v[i] = (i64)((n - i) / 4); for (size_t k = 0; k < n / 200; k++) swap(v[g() % n], v[g() % n]); }
  else if (kind == "sorted") { for (size_t i = 0; i < n; i++) v[i] = (i64)i * 3; }
  else if (kind == "sorted_95_tail") { for (size_t i = 0; i < n; i++) v[i] = (i64)g(); sort(v.begin(), v.begin() + (n * 95) / 100); }
  else if (kind == "sorted_1pct_swaps") { for (size_t i = 0; i < n; i++) v[i] = (i64)i; for (size_t k = 0; k < n / 100; k++) swap(v[g() % n], v[g() % n]); }
  else if (kind == "sorted_0.1pct_swaps") { for (size_t i = 0; i < n; i++) v[i] = (i64)i; for (size_t k = 0; k < n / 1000; k++) swap(v[g() % n], v[g() % n]); }
  else if (kind == "sorted_runs_1k") { for (size_t i = 0; i < n; i++) v[i] = (i64)g(); for (size_t off = 0; off < n; off += 1000) sort(v.begin() + off, v.begin() + min(off + 1000, n)); }
  else if (kind == "interleaved") { for (size_t i = 0; i < n; i++) v[i] = (i64)((i & 1) ? ((n - 1 - i) * 100ull) : (i * 100ull)); }
  else if (kind == "random_p5") { for (size_t i = 0; i < n; i++) v[i] = (g() % 20 == 0) ? (i64)g() : 0; }
  else if (kind == "random_d20") { for (size_t i = 0; i < n; i++) v[i] = (i64)(g() % 20); }
  return v;
}

template <class T, class Fn>
double bench_ms(const vector<T>& input, Fn fn, int reps, const vector<T>& ref, bool& ok) {
  vector<double> ts;
  vector<T> out;
  for (int r = 0; r < reps; r++) {
    out = input;
    auto t0 = chrono::steady_clock::now();
    fn(out.data(), out.size());
    ts.push_back(chrono::duration<double, milli>(chrono::steady_clock::now() - t0).count());
    if (out != ref) ok = false;
  }
  sort(ts.begin(), ts.end());
  return ts[reps / 2];
}

int main(int argc, char** argv) {
  size_t N = argc > 1 ? strtoull(argv[1], nullptr, 10) : 10000000ull;
  int reps = N >= 5000000 ? 3 : 5;
  mt19937_64 g(42);
  bool all_ok = true;

  printf("== int64, n = %zu (ms, median) ==\n", N);
  printf("%-18s %10s %10s %10s %10s | vs std::sort  vs lsd11  vs msd8\n",
         "distribution", "std::sort", "lsd11_fair", "msd8_fair", "cdfsort");
  for (string k : {"uniform_64bit", "timestamps_ns", "normal", "zipf_1.2", "outlier_sandwich",
                   "heavy_50pct_zero", "random_p5", "random_d20", "pipe_organ", "near_rev_dups",
                   "sorted", "sorted_95_tail", "sorted_1pct_swaps", "sorted_0.1pct_swaps",
                   "sorted_runs_1k", "interleaved"}) {
    vector<i64> in = gen_i64(k, N, g), ref = in;
    sort(ref.begin(), ref.end());
    bool ok = true;
    double t_std = bench_ms(in, [](i64* a, size_t n){ sort(a, a + n); }, reps, ref, ok);
    double t_lsd = bench_ms(in, fair_lsd11_i64, reps, ref, ok);
    double t_msd = bench_ms(in, fair_msd8_i64, reps, ref, ok);
    double t_cdf = bench_ms(in, [](i64* a, size_t n){ cdfsort::sort(a, n); }, reps, ref, ok);
    all_ok &= ok;
    printf("%-18s %10.1f %10.1f %10.1f %10.1f | %11.2fx %8.2fx %7.2fx%s\n",
           k.c_str(), t_std, t_lsd, t_msd, t_cdf, t_std / t_cdf, t_lsd / t_cdf, t_msd / t_cdf, ok ? "" : " FAIL");
    fflush(stdout);
  }

  printf("\n== uint32 & double, n = %zu (ms, median) ==\n", N);
  printf("%-18s %10s %10s %10s | vs std::sort  vs lsd11\n", "type/dist", "std::sort", "lsd11_fair", "cdfsort");
  {
    vector<u32> in(N); for (auto& x : in) x = (u32)g();
    vector<u32> ref = in; sort(ref.begin(), ref.end()); bool ok = true;
    double t1 = bench_ms(in, [](u32* a, size_t n){ sort(a, a + n); }, reps, ref, ok);
    double t2 = bench_ms(in, fair_lsd11_u32, reps, ref, ok);
    double t3 = bench_ms(in, [](u32* a, size_t n){ cdfsort::sort(a, n); }, reps, ref, ok);
    all_ok &= ok;
    printf("%-18s %10.1f %10.1f %10.1f | %11.2fx %8.2fx%s\n", "u32/uniform", t1, t2, t3, t1 / t3, t2 / t3, ok ? "" : " FAIL");
  }
  {
    vector<double> in(N); uniform_real_distribution<double> d(0, 1); for (auto& x : in) x = d(g);
    vector<double> ref = in; sort(ref.begin(), ref.end()); bool ok = true;
    double t1 = bench_ms(in, [](double* a, size_t n){ sort(a, a + n); }, reps, ref, ok);
    double t2 = bench_ms(in, fair_lsd11_f64, reps, ref, ok);
    double t3 = bench_ms(in, [](double* a, size_t n){ cdfsort::sort(a, n); }, reps, ref, ok);
    all_ok &= ok;
    printf("%-18s %10.1f %10.1f %10.1f | %11.2fx %8.2fx%s\n", "f64/uniform_01", t1, t2, t3, t1 / t3, t2 / t3, ok ? "" : " FAIL");
  }
  {
    vector<double> in(N); lognormal_distribution<double> d(0, 2.5); for (auto& x : in) x = d(g);
    vector<double> ref = in; sort(ref.begin(), ref.end()); bool ok = true;
    double t1 = bench_ms(in, [](double* a, size_t n){ sort(a, a + n); }, reps, ref, ok);
    double t2 = bench_ms(in, fair_lsd11_f64, reps, ref, ok);
    double t3 = bench_ms(in, [](double* a, size_t n){ cdfsort::sort(a, n); }, reps, ref, ok);
    all_ok &= ok;
    printf("%-18s %10.1f %10.1f %10.1f | %11.2fx %8.2fx%s\n", "f64/lognormal", t1, t2, t3, t1 / t3, t2 / t3, ok ? "" : " FAIL");
  }
  {
    vector<double> in(N); uniform_real_distribution<double> u(1e-9, 1.0);
    for (auto& x : in) { double z = u(g); x = 1.0 / (z * z); }
    vector<double> ref = in; sort(ref.begin(), ref.end()); bool ok = true;
    double t1 = bench_ms(in, [](double* a, size_t n){ sort(a, a + n); }, reps, ref, ok);
    double t2 = bench_ms(in, fair_lsd11_f64, reps, ref, ok);
    double t3 = bench_ms(in, [](double* a, size_t n){ cdfsort::sort(a, n); }, reps, ref, ok);
    all_ok &= ok;
    printf("%-18s %10.1f %10.1f %10.1f | %11.2fx %8.2fx%s\n", "f64/pareto_heavy", t1, t2, t3, t1 / t3, t2 / t3, ok ? "" : " FAIL");
  }
  {
    vector<float> in(N); uniform_real_distribution<double> u(1e-7, 1.0);
    for (auto& x : in) { double z = u(g); x = (float)(1.0 / z); }
    vector<float> ref = in; sort(ref.begin(), ref.end()); bool ok = true;
    double t1 = bench_ms(in, [](float* a, size_t n){ sort(a, a + n); }, reps, ref, ok);
    double t3 = bench_ms(in, [](float* a, size_t n){ cdfsort::sort(a, n); }, reps, ref, ok);
    all_ok &= ok;
    printf("%-18s %10.1f %10s %10.1f | %11.2fx %9s%s\n", "f32/pareto_heavy", t1, "-", t3, t1 / t3, "-", ok ? "" : " FAIL");
  }

  printf("\ncorrectness: %s\n", all_ok ? "ALL PASSED" : "FAILURE");
  return all_ok ? 0 : 1;
}

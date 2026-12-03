// Unified benchmark & verification harness comparing cdfsort against:
//   - Google Highway VQSort (AVX2/AVX-512 SIMD baseline)
//   - IPS4o (In-place Parallel Super Scalar Samplesort)
//   - IPS2Ra (In-place Parallel Super Scalar Radix Sort)
//   - LearnedSort 2.0 (empirical-CDF / RMI distribution sort)
//   - pdqsort, ska_sort, BlockQuicksort, std::sort
//
// Build via CMake:
//   cmake -B build -DCMAKE_BUILD_TYPE=Release -DCDFSORT_BUILD_BENCH_SUITES=ON
//   cmake --build build -j --target bench_suites

#include "cdfsort.hpp"
#include "hwy/contrib/sort/vqsort.h"
#include "ips4o.hpp"
#include "ips2ra.hpp"
#include "learned_sort.h"
#include "pdqsort.h"
#include "ska_sort.hpp"
#include "blocked_double_pivot_check_mosqrt.h++"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using u32 = uint32_t;
using u64 = uint64_t;
using i32 = int32_t;
using i64 = int64_t;

struct Options {
  std::vector<size_t> sizes = {1000000};
  std::string dtype = "u64";
  std::string dist = "default";
  std::string algos = "all";
  std::string dataset_path;
  std::string format = "text";
  size_t limit = 0;
  int reps = 5;
  bool verify = true;
  bool shuffle = false;
};

bool csv_contains(const std::string& filter, const std::string& name) {
  if (filter == "all") return true;
  size_t start = 0;
  while (start < filter.size()) {
    size_t comma = filter.find(',', start);
    std::string tok = (comma == std::string::npos)
                          ? filter.substr(start)
                          : filter.substr(start, comma - start);
    if (tok == name) return true;
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return false;
}

template <class T>
uint64_t xor_sum_hash(const std::vector<T>& v) {
  uint64_t h1 = 0, h2 = 0;
  for (const T& x : v) {
    uint64_t u = 0;
    std::memcpy(&u, &x, sizeof(T));
    uint64_t z = u * 0x9E3779B97F4A7C15ull;
    z ^= z >> 30;
    h1 ^= z;
    h2 += z;
  }
  return h1 ^ (h2 * 0xBF58476D1CE4E5B9ull);
}

template <class T>
bool verify_sorted(const std::vector<T>& out, const std::vector<T>& ref, uint64_t ref_hash) {
  if (out.size() != ref.size()) return false;
  if constexpr (std::is_integral_v<T>) {
    return out == ref;
  } else {
    if (xor_sum_hash(out) != ref_hash) return false;
    return std::is_sorted(out.begin(), out.end());
  }
}

template <class T>
T clamp_double_to_key(double val) {
  if constexpr (std::is_floating_point_v<T>) {
    return static_cast<T>(val);
  } else {
    const double lo = static_cast<double>(std::numeric_limits<T>::lowest());
    const double hi = static_cast<double>(std::numeric_limits<T>::max());
    if (val <= lo) return std::numeric_limits<T>::lowest();
    if (val >= hi) return std::numeric_limits<T>::max();
    return static_cast<T>(val);
  }
}

template <class T>
std::vector<T> make_zipf(size_t n, double s, std::mt19937_64& rng) {
  std::vector<T> v(n);
  if (n == 0) return v;
  const size_t dom = std::min<size_t>(std::max<size_t>(n, 16), 100000);
  std::vector<double> cdf(dom);
  double sum = 0.0;
  for (size_t k = 1; k <= dom; ++k) {
    sum += 1.0 / std::pow(static_cast<double>(k), s);
    cdf[k - 1] = sum;
  }
  std::uniform_real_distribution<double> u(0.0, sum);
  for (size_t i = 0; i < n; ++i) {
    double r = u(rng);
    auto it = std::lower_bound(cdf.begin(), cdf.end(), r);
    size_t rank = static_cast<size_t>(it - cdf.begin()) + 1;
    v[i] = static_cast<T>(rank);
  }
  return v;
}

template <class T>
std::vector<T> generate_dist(const std::string& dist, size_t n, uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::vector<T> v(n);
  if (n == 0) return v;

  if (dist == "uniform" || dist == "random") {
    if constexpr (std::is_floating_point_v<T>) {
      std::uniform_real_distribution<double> d(-1e6, 1e6);
      for (auto& x : v) x = static_cast<T>(d(rng));
    } else {
      for (auto& x : v) x = static_cast<T>(rng());
    }
  } else if (dist == "random_d20") {
    for (auto& x : v) x = static_cast<T>(rng() % 20);
  } else if (dist == "random_p5") {
    for (size_t i = 0; i < n; ++i) {
      if ((rng() % 100) < 5) {
        if constexpr (std::is_floating_point_v<T>) {
          std::uniform_real_distribution<double> d(1.0, 1e6);
          v[i] = static_cast<T>(d(rng));
        } else {
          v[i] = static_cast<T>(rng());
        }
      } else {
        v[i] = static_cast<T>(0);
      }
    }
  } else if (dist == "random_s95") {
    if constexpr (std::is_floating_point_v<T>) {
      std::uniform_real_distribution<double> d(0.0, 1e6);
      for (auto& x : v) x = static_cast<T>(d(rng));
    } else {
      for (auto& x : v) x = static_cast<T>(rng());
    }
    size_t pref = (n * 95) / 100;
    std::sort(v.begin(), v.begin() + pref);
  } else if (dist == "unsorted_head_s95") {
    if constexpr (std::is_floating_point_v<T>) {
      std::uniform_real_distribution<double> d(0.0, 1e6);
      for (auto& x : v) x = static_cast<T>(d(rng));
    } else {
      for (auto& x : v) x = static_cast<T>(rng());
    }
    size_t head = n / 20;
    std::sort(v.begin() + head, v.end());
  } else if (dist == "mid_mode_45pct") {
    for (size_t i = 0; i < n; ++i) {
      u64 r = rng() % 100;
      if (r < 45) v[i] = static_cast<T>(1000000000ull);
      else if (r < 70) v[i] = static_cast<T>(rng() % 999999999ull);
      else v[i] = static_cast<T>(1000000001ull + (rng() % 1000000000ull));
    }
  } else if (dist == "random_z1") {
    v = make_zipf<T>(n, 1.0, rng);
  } else if (dist == "zipf_1.2") {
    v = make_zipf<T>(n, 1.2, rng);
  } else if (dist == "normal") {
    double scale = std::is_floating_point_v<T> ? 1.0 : 1e6;
    std::normal_distribution<double> d(0.0, scale);
    for (auto& x : v) x = clamp_double_to_key<T>(d(rng));
  } else if (dist == "lognormal") {
    double scale = std::is_floating_point_v<T> ? 1.0 : 1000.0;
    std::lognormal_distribution<double> d(0.0, 1.5);
    for (auto& x : v) x = clamp_double_to_key<T>(d(rng) * scale);
  } else if (dist == "exponential") {
    double scale = std::is_floating_point_v<T> ? 1.0 : 1e6;
    std::exponential_distribution<double> d(2.0);
    for (auto& x : v) x = clamp_double_to_key<T>(d(rng) * scale);
  } else if (dist == "chi_squared") {
    double scale = std::is_floating_point_v<T> ? 1.0 : 1e4;
    std::chi_squared_distribution<double> d(4.0);
    for (auto& x : v) x = clamp_double_to_key<T>(d(rng) * scale);
  } else if (dist == "mix_gauss") {
    double means[5] = {-500.0, -150.0, 0.0, 200.0, 600.0};
    double scale = std::is_floating_point_v<T> ? 1.0 : 1e4;
    std::normal_distribution<double> d(0.0, 25.0);
    for (size_t i = 0; i < n; ++i) {
      v[i] = clamp_double_to_key<T>((means[rng() % 5] + d(rng)) * scale);
    }
  } else if (dist == "root_dups") {
    size_t r = static_cast<size_t>(std::sqrt(static_cast<double>(n)));
    if (r < 2) r = 2;
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(i % r);
    std::shuffle(v.begin(), v.end(), rng);
  } else if (dist == "two_dups") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(rng() & 1);
  } else if (dist == "eight_dups") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(rng() & 7);
  } else if (dist == "modulo_16") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(i & 15);
    std::shuffle(v.begin(), v.end(), rng);
  } else if (dist == "outlier_sandwich") {
    const T lo = std::is_floating_point_v<T>
                     ? static_cast<T>(-1e12)
                     : std::numeric_limits<T>::lowest();
    const T hi = std::is_floating_point_v<T>
                     ? static_cast<T>(1e12)
                     : std::numeric_limits<T>::max();
    for (size_t i = 0; i < n; ++i) {
      u64 r = rng() % 100;
      if (r == 0) v[i] = lo + static_cast<T>(rng() % 1000);
      else if (r == 1) v[i] = hi - static_cast<T>(rng() % 1000);
      else v[i] = static_cast<T>(1000000 + (rng() % 1000000));
    }
  } else if (dist == "heavy_50pct_zero") {
    for (size_t i = 0; i < n; ++i) {
      if (rng() & 1) v[i] = static_cast<T>(0);
      else v[i] = static_cast<T>(rng() % 1000000000ull);
    }
  } else if (dist == "timestamps_ns") {
    for (size_t i = 0; i < n; ++i) {
      v[i] = static_cast<T>(1764691200000000000ull + (rng() % 86400000000000ull));
    }
  } else if (dist == "pipe_organ") {
    for (size_t i = 0; i < n / 2; ++i) v[i] = static_cast<T>(i * 3);
    for (size_t i = n / 2; i < n; ++i) v[i] = static_cast<T>((n - i) * 3);
  } else if (dist == "near_rev_dups") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>((n - i) / 4);
    for (size_t k = 0; k < n / 200; ++k) std::swap(v[rng() % n], v[rng() % n]);
  } else if (dist == "sorted") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(i);
  } else if (dist == "reverse") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(n - i);
  } else if (dist == "all_equal") {
    std::fill(v.begin(), v.end(), static_cast<T>(42));
  } else if (dist == "interleaved_asc_desc") {
    for (size_t i = 0; i < n; ++i) {
      v[i] = static_cast<T>((i & 1) ? ((n - 1 - i) * 100ull) : (i * 100ull));
    }
  } else if (dist == "sorted_1pct_swaps") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(i);
    for (size_t k = 0; k < n / 100; ++k) std::swap(v[rng() % n], v[rng() % n]);
  } else if (dist == "sorted_0.1pct_swaps") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(i);
    for (size_t k = 0; k < n / 1000; ++k) std::swap(v[rng() % n], v[rng() % n]);
  } else if (dist == "sorted_runs_1k") {
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<T>(rng());
    for (size_t off = 0; off < n; off += 1000) {
      std::sort(v.begin() + off, v.begin() + std::min(off + 1000, n));
    }
  } else if (dist == "pareto") {
    std::uniform_real_distribution<double> u(1e-9, 1.0);
    double scale = std::is_floating_point_v<T> ? 1.0 : 1000.0;
    for (size_t i = 0; i < n; ++i) {
      double z = u(rng);
      v[i] = clamp_double_to_key<T>(scale / (z * z));
    }
  } else {
    std::fprintf(stderr, "Unknown distribution: %s\n", dist.c_str());
    std::exit(2);
  }
  return v;
}

template <class T>
std::vector<T> load_dataset(const std::string& path, const std::string& fmt, size_t limit) {
  std::vector<T> data;
  if (fmt == "text") {
    std::ifstream ifs(path);
    if (!ifs) {
      std::fprintf(stderr, "Failed to open dataset: %s\n", path.c_str());
      std::exit(2);
    }
    T val{};
    while ((limit == 0 || data.size() < limit) && (ifs >> val)) data.push_back(val);
  } else if (fmt == "bin" || fmt == "sosd") {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
      std::fprintf(stderr, "Failed to open binary dataset: %s\n", path.c_str());
      std::exit(2);
    }
    std::streamsize bytes = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    if (fmt == "sosd" && bytes >= static_cast<std::streamsize>(sizeof(uint64_t))) {
      uint64_t count = 0;
      ifs.read(reinterpret_cast<char*>(&count), sizeof(uint64_t));
      size_t n = static_cast<size_t>(count);
      if (limit > 0 && limit < n) n = limit;
      data.resize(n);
      ifs.read(reinterpret_cast<char*>(data.data()),
               static_cast<std::streamsize>(n * sizeof(T)));
    } else {
      size_t n = static_cast<size_t>(bytes) / sizeof(T);
      if (limit > 0 && limit < n) n = limit;
      data.resize(n);
      ifs.read(reinterpret_cast<char*>(data.data()),
               static_cast<std::streamsize>(n * sizeof(T)));
    }
  } else {
    std::fprintf(stderr, "Unknown format: %s (expected text, bin, sosd)\n", fmt.c_str());
    std::exit(2);
  }
  return data;
}

template <class T>
inline auto ips2ra_extractor() {
  if constexpr (std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t>) {
    return [](const T& x) { return x; };
  } else if constexpr (std::is_same_v<T, int32_t>) {
    return [](const int32_t& x) -> uint32_t {
      return static_cast<uint32_t>(x) ^ 0x80000000u;
    };
  } else if constexpr (std::is_same_v<T, int64_t>) {
    return [](const int64_t& x) -> uint64_t {
      return static_cast<uint64_t>(x) ^ 0x8000000000000000ull;
    };
  } else if constexpr (std::is_same_v<T, float>) {
    return [](const float& x) -> uint32_t {
      return cdfsort::detail::f32_to_u32(x);
    };
  } else if constexpr (std::is_same_v<T, double>) {
    return [](const double& x) -> uint64_t {
      return cdfsort::detail::f64_to_u64(x);
    };
  }
}

template <class T, class Fn>
double measure_median_ms(const std::vector<T>& input,
                         const std::vector<T>& ref,
                         uint64_t ref_hash,
                         int reps,
                         bool verify,
                         Fn fn,
                         bool& ok) {
  std::vector<double> times;
  times.reserve(static_cast<size_t>(reps));
  std::vector<T> buf;
  for (int r = 0; r < reps; ++r) {
    buf = input;
    auto t0 = std::chrono::steady_clock::now();
    fn(buf);
    auto t1 = std::chrono::steady_clock::now();
    times.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
    if (verify && !verify_sorted(buf, ref, ref_hash)) ok = false;
  }
  std::sort(times.begin(), times.end());
  return times[times.size() / 2];
}

template <class T>
bool run_benchmark_for_input(const std::string& label,
                             const std::string& tname,
                             const std::vector<T>& input,
                             const Options& opt) {
  std::vector<T> ref = input;
  if (opt.verify) std::sort(ref.begin(), ref.end());
  const uint64_t ref_hash = opt.verify ? xor_sum_hash(input) : 0;

  struct Entry {
    std::string name;
    double ms = -1.0;
    bool ok = true;
  };
  std::vector<Entry> results;

  auto run_one = [&](const std::string& name, auto fn) {
    if (!csv_contains(opt.algos, name)) return;
    bool ok = true;
    double ms = measure_median_ms(input, ref, ref_hash, opt.reps, opt.verify, fn, ok);
    results.push_back({name, ms, ok});
  };

  run_one("std::sort", [](std::vector<T>& v) { std::sort(v.begin(), v.end()); });
  run_one("pdqsort", [](std::vector<T>& v) { pdqsort(v.begin(), v.end()); });
  run_one("blockq", [](std::vector<T>& v) { blocked_double_pivot_check_mosqrt::sort(v); });
  run_one("ska_sort", [](std::vector<T>& v) { ska_sort(v.begin(), v.end()); });
  run_one("ips4o", [](std::vector<T>& v) { ips4o::sort(v.begin(), v.end()); });
  run_one("ips2ra", [](std::vector<T>& v) {
    ips2ra::sort(v.begin(), v.end(), ips2ra_extractor<T>());
  });
  run_one("learned", [](std::vector<T>& v) { learned_sort::sort(v.begin(), v.end()); });
  if constexpr (!std::is_same_v<T, double>) {
    run_one("vqsort", [](std::vector<T>& v) {
      hwy::VQSort(v.data(), v.size(), hwy::SortAscending());
    });
  } else {
    if (hwy::VQSortHaveFloat64()) {
      run_one("vqsort", [](std::vector<T>& v) {
        hwy::VQSort(v.data(), v.size(), hwy::SortAscending());
      });
    }
  }
  run_one("cdfsort", [](std::vector<T>& v) { cdfsort::sort(v.data(), v.size()); });

  bool all_ok = true;
  std::printf("%-18s %-6s n=%-10zu", label.c_str(), tname.c_str(), input.size());
  for (const auto& e : results) {
    all_ok &= e.ok;
    std::printf(" | %s:%.2fms%s", e.name.c_str(), e.ms, e.ok ? "" : "!");
  }
  std::printf("\n");
  std::fflush(stdout);
  return all_ok;
}

template <class T>
bool run_type(const std::string& tname, const Options& opt) {
  if (!opt.dataset_path.empty()) {
    auto data = load_dataset<T>(opt.dataset_path, opt.format, opt.limit);
    size_t slash = opt.dataset_path.find_last_of("/\\");
    std::string label = (slash == std::string::npos) ? opt.dataset_path : opt.dataset_path.substr(slash + 1);
    if (opt.shuffle) {
      std::mt19937_64 rng(0x5eed123456789abcULL);
      std::shuffle(data.begin(), data.end(), rng);
      label += "_shuf";
    }
    return run_benchmark_for_input(label, tname, data, opt);
  }

  std::vector<std::string> dists;
  if (opt.dist == "default") {
    dists = {"uniform",    "random_d20", "random_p5",   "random_s95",
             "random_z1",  "normal",     "lognormal",   "root_dups",
             "two_dups",   "outlier_sandwich", "pipe_organ"};
  } else if (opt.dist == "all") {
    dists = {"uniform",     "random_d20",       "random_p5",   "random_s95",
             "unsorted_head_s95", "mid_mode_45pct",
             "random_z1",   "zipf_1.2",         "normal",      "lognormal",
             "exponential", "chi_squared",      "mix_gauss",   "root_dups",
             "two_dups",    "eight_dups",       "modulo_16",   "outlier_sandwich",
             "heavy_50pct_zero", "timestamps_ns", "pipe_organ", "near_rev_dups",
             "sorted",      "reverse",          "all_equal",
             "interleaved_asc_desc", "sorted_1pct_swaps", "sorted_0.1pct_swaps",
             "sorted_runs_1k", "pareto"};
  } else {
    size_t start = 0;
    while (start < opt.dist.size()) {
      size_t comma = opt.dist.find(',', start);
      dists.push_back((comma == std::string::npos)
                          ? opt.dist.substr(start)
                          : opt.dist.substr(start, comma - start));
      if (comma == std::string::npos) break;
      start = comma + 1;
    }
  }

  bool ok = true;
  for (size_t n : opt.sizes) {
    for (const auto& d : dists) {
      auto data = generate_dist<T>(d, n, 42);
      ok &= run_benchmark_for_input(d, tname, data, opt);
    }
  }
  return ok;
}

std::vector<size_t> parse_sizes(const std::string& s) {
  std::vector<size_t> out;
  size_t start = 0;
  while (start < s.size()) {
    size_t comma = s.find(',', start);
    std::string tok = (comma == std::string::npos) ? s.substr(start) : s.substr(start, comma - start);
    out.push_back(std::strtoull(tok.c_str(), nullptr, 10));
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return out;
}

void print_usage(const char* prog) {
  std::printf(
      "Usage: %s [options]\n"
      "  --size N          Array size (default: 1000000)\n"
      "  --sizes N1,N2,... Multiple sizes\n"
      "  --type TYPE       u64|i64|u32|i32|f64|f32|all (default: u64)\n"
      "  --dist DIST       default|all|<comma-separated distributions>\n"
      "  --algos LIST      all|std::sort,pdqsort,blockq,ska_sort,ips4o,ips2ra,learned,vqsort,cdfsort\n"
      "  --dataset PATH    Load real-world dataset file\n"
      "  --format FMT      text|bin|sosd (default: text)\n"
      "  --limit N         Max elements to load from --dataset (0 = all)\n"
      "  --reps R          Repetitions per measurement (default: 5)\n"
      "  --no-verify       Skip post-sort correctness checks\n",
      prog);
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "Missing value for %s\n", arg.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (arg == "--size") opt.sizes = {std::strtoull(next().c_str(), nullptr, 10)};
    else if (arg == "--sizes") opt.sizes = parse_sizes(next());
    else if (arg == "--type") opt.dtype = next();
    else if (arg == "--dist") opt.dist = next();
    else if (arg == "--algos") opt.algos = next();
    else if (arg == "--dataset") opt.dataset_path = next();
    else if (arg == "--format") opt.format = next();
    else if (arg == "--limit") opt.limit = std::strtoull(next().c_str(), nullptr, 10);
    else if (arg == "--shuffle") opt.shuffle = true;
    else if (arg == "--reps") opt.reps = std::atoi(next().c_str());
    else if (arg == "--no-verify") opt.verify = false;
    else if (arg == "--help" || arg == "-h") { print_usage(argv[0]); return 0; }
    else { std::fprintf(stderr, "Unknown option: %s\n", arg.c_str()); return 2; }
  }

  bool ok = true;
  bool any = false;
  if (csv_contains(opt.dtype, "u64")) { any = true; ok &= run_type<u64>("u64", opt); }
  if (csv_contains(opt.dtype, "i64")) { any = true; ok &= run_type<i64>("i64", opt); }
  if (csv_contains(opt.dtype, "u32")) { any = true; ok &= run_type<u32>("u32", opt); }
  if (csv_contains(opt.dtype, "i32")) { any = true; ok &= run_type<i32>("i32", opt); }
  if (csv_contains(opt.dtype, "f64")) { any = true; ok &= run_type<double>("f64", opt); }
  if (csv_contains(opt.dtype, "f32")) { any = true; ok &= run_type<float>("f32", opt); }
  if (!any) {
    std::fprintf(stderr, "Unknown --type: %s\n", opt.dtype.c_str());
    return 2;
  }
  return ok ? 0 : 1;
}

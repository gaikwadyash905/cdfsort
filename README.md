# cdfsort

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17%20header--only-00599C.svg)](include/cdfsort.hpp)
[![Platforms](https://img.shields.io/badge/arch-x86__64%20%7C%20ARM64-success.svg)](results/test_all.txt)
[![DOI](https://zenodo.org/badge/DOI/10.5281/zenodo.24769858.svg)](https://doi.org/10.5281/zenodo.24769858)

> Fast, single-header C++17 sorting library that splits numbers evenly using their own distribution — no SIMD needed. Supports `int32_t`, `uint32_t`, `int64_t`, `uint64_t`, `float`, and `double`.

`cdfsort::sort(data, n)` estimates the empirical cumulative distribution from a small sample so each bucket receives roughly equal mass. Dedicated linear-time paths handle small key ranges (`< 4096`), heavy dominant duplicates (`>= 1/3` identical keys), and nearly sorted inputs (`sorted`, `reversed`, short unsorted heads/tails, or `< n/16` scattered inversions) without full bucket recursion.

### At a Glance (`Intel Core i5-8365U AVX2 · GCC 16.2.1`)

| Metric | Verified Result |
| :--- | :--- |
| **vs. `std::sort` on messy/skewed `10M` `u64`** | **`6.1×–13.8×` faster** (`random_d20`: `35.45 ms`, `root_dups`: `40.26 ms`, `random_s95`: `55.52 ms`, `outlier_sandwich`: `135.98 ms`) |
| **vs. SIMD `vqsort` on structure & extremes** | **`1.6×–4.5×` faster** on `random_d20`, `root_dups`, `random_s95`, `unsorted_head_s95`, `sorted_1pct_swaps`, `outlier_sandwich` |
| **vs. `std::sort` on shuffled `20M` SOSD real data** | **`2.29×–2.45×` faster** (`books_20M`, `fb_20M`, `osm_20M`) |
| **Per-thread footprint** | Single `512.1 KiB` shared workspace (`Workspace`) + `<= 32 MiB` TLS scratch cap + strict `release_scratch()` |
| **Verification (`make test-all`)** | GCC + Clang (`ASan+UBSan` + `858k+` libFuzzer runs) + `x86_64` & `ARM64` QEMU + `sort-research-rs` (`34/34`) + `LearnedSort` (`24/24`) |

---

## Quick Start

Drop [include/cdfsort.hpp](include/cdfsort.hpp) into your project, or link `cdfsort::cdfsort` via CMake:

```cpp
#include "cdfsort.hpp"
#include <vector>

int main() {
  std::vector<int64_t> values = {42, -7, 1'000'000, 0, -999};
  cdfsort::sort(values.data(), values.size());

  // Optional: release shared thread-local workspace & cached scratch memory.
  cdfsort::release_scratch();
}
```

### Build, Test & Benchmark

Single-command targets in [Makefile](Makefile) cover standalone checks, both major compilers, two CPU architectures (`x86_64` and `ARM64`), and external test/benchmark suites:

```bash
# Core verification
make test                    # Release IEEE-754 totalOrder + adversarial patterns + 12,000 fuzz checks
make CXX=clang++ sanitize    # Clang ASan + UBSan verification suite (4,800 fuzz checks + release_scratch)
make fuzz                    # Large (1 MiB) + deep (lowered thresholds) Clang libFuzzer + ASan + UBSan

# Multi-compiler, dual-architecture, and unified runs
make test-gcc                # Clean CMake Release build + CTest + ./build-gcc/test_cdfsort 1500
make test-clang              # Clean CMake Release build + CTest + ASan/UBSan + libFuzzer
make test-arch               # x86_64 (-march=native), x86_64 baseline (-mno-avx -mno-avx2), and ARM64 (aarch64 via QEMU)
make test-all                # Runs test-gcc + test-clang + test-arch (+ test-third-party if third_party/ exists)

# Optional external suites (Voultapher/sort-research-rs, IPS4o, IPS2Ra, LearnedSort, Highway vqsort)
make setup-cross             # Optional: downloads Zig 0.17.1 into .tools/zig for ARM64 cross-compilation
make setup-third-party       # Optional: clones sort-research-rs, ips4o-benchmark-suite, LearnedSort, highway
make test-third-party        # 34 sort-research-rs Rust FFI tests + 24 LearnedSort GTest cases (1M keys each)
make bench-suites            # Multi-size scaling (u64 10k..10M; u32/f64 @ 10M) vs 8 third-party baselines
make bench-real              # Shuffled 20M-key real-world SOSD datasets (Books, Facebook, OSM)
make bench-rs                # Criterion hot-cache vs cold-cache scaling (100..1M) vs ipnsort, vqsort, pdqsort, std::sort
```

For custom `bench_suites` sweeps and dataset flags, see [BENCHMARKS.md](BENCHMARKS.md).

---

## Repository Layout

```text
cdfsort/
├── include/cdfsort.hpp     # Single-header implementation (1,031 lines, C++17, MIT)
├── tests/
│   ├── test_cdfsort.cpp    # IEEE-754 totalOrder, 20 adversarial patterns, regression & fuzz checks
│   └── fuzz_cdfsort.cpp    # Standalone libFuzzer + ASan + UBSan harness
├── bench/
│   ├── bench.cpp           # Standalone fair comparison vs std::sort, 11-bit LSD radix, and 8-bit MSD radix
│   └── bench_suites.cpp    # Multi-suite runner against vqsort, IPS4o, IPS2Ra, LearnedSort, pdqsort, ska_sort
├── assets/                 # Benchmark SVG charts rendered in README
├── results/                # Latest verification logs and benchmark summary
├── BENCHMARKS.md           # Third-party setup and custom benchmark instructions
├── CITATION.cff            # GitHub & Zenodo citation metadata
├── CMakeLists.txt
├── Makefile
└── LICENSE                 # MIT
```

---

## Algorithm Overview & Pseudocode

1. **Presorted / Reversed / Nearly-Ordered Paths (`try_nearly_ordered`):**
   - Strictly sorted inputs return immediately (`0` writes); reverse-sorted inputs flip in place.
   - When total descents (or ascents, after flipping) are `< n/16` **and** a jittered 256-sample check confirms global monotonicity (`globally_ordered`, non-periodic to avoid aliasing on fixed-length runs like `sorted_runs_1k`), `try_nearly_ordered` applies:
     * **Sorted prefix + short tail** (`first_inv >= n/2`) or **short head + sorted suffix** (`suf <= n/2`): sorts only the unsorted slice and merges once.
     * **Scattered inversions** (e.g., `0.1%–1%` random swaps across a sorted array): extracts out-of-order spikes into a bounded scratch buffer (`<= n/16` capacity) while compacting a non-decreasing backbone in place, sorts only the extracted spikes, and backward-merges. If misplaced keys exceed the cap, the permutation is restored cleanly and drops into `cdfsort`.
   - Non-monotone multi-run inputs (e.g., interleaved ascending/descending streams or many independent `1k` sorted runs) bypass this path and go straight to CDF partitioning.
2. **Small Key Universes (`range < 4096`):** Runs a single-pass counting sort (`small_range_sort`) with zero heap scratch.
3. **Dominant-Mode Compaction (`freq >= s/3`):** Two-candidate Misra-Gries pass over the sample detects heavy repeated keys. At the root, strictly `< mode` and `> mode` keys are compacted into `O(lt + gt)` scratch, the equal span is filled once, and recursion skips the mode.
4. **Outlier-Resilient Sampled CDF (`m > 65,536`):** Draws `4 * B` keys at runtime SplitMix64 indices (`B <= 512 / 1024 / 2048` by partition size). If the inner `~96.8%` quantile band occupies `< 25%` of total cells (`c_qhi - c_qlo < cells / 4`), it re-bins `[inner_lo, inner_hi]` across `B - 2` buckets and isolates both extreme tails into buckets `0` and `B - 1`.
5. **Exact Histogram Base (`m <= 65,536`) & Insertion Cutoff (`m <= 32`):** Bins keys into power-of-two cells, merges adjacent cells into `~8`-element buckets (`<= 2048`), checks for already-monotone sub-buckets via a 16-element probe, and bottoms out at fused copy + insertion sort.
6. **IEEE-754 `totalOrder` Floats:** Maps `float` / `double` via strict-aliasing-safe `memcpy` bit flips (`-qNaN < -inf < ... < -0.0 < +0.0 < ... < +inf < +qNaN`), fusing `minmax` into the forward transform (`fwd_float_minmax`).

### Pseudocode

```text
procedure CDFSORT(A, n):
    if n <= 256 or n > 2^32 - 1:
        return std::sort(A, n)

    (descents, ascents) <- SCAN_ORDER(A, n)
    if descents == 0: return
    if ascents  == 0: return REVERSE(A, n)

    if (descents < n/16 or ascents < n/16) and JITTERED_GLOBAL_ORDER(A, n):
        if prefix >= n/2 or suffix >= n/2:
            return SORT_SHORT_SLICE_AND_MERGE(A, n)
        if REPAIR_BACKBONE_AND_MERGE(A, n, max_bad <= n/16):
            return                          // Restores permutation and falls through on bailout

    (lo, hi) <- MINMAX(A, n)                // Fused into forward IEEE totalOrder bit-flip for floats
    range <- off(hi, lo)
    if range == 0: return
    if range < 4096:
        return COUNTING_SORT(A, lo, range)  // 0 heap scratch

    if n > 65536:
        B <- min(n / 64, B_cap(n))          // 512 (<=256K), 1024 (<=1M), 2048 (>1M)
        sample <- RANDOM_SAMPLE(A, 4 * B, seed)
        if MISRA_GRIES_MODE(sample, >= 1/3, mode):
            return COMPACT_THREE_WAY_AND_RECURSE(A, n, mode)   // O(lt + gt) scratch
        tb <- CLIPPED_CDF(sample, [c_qlo, c_qhi])              // Isolates tails when span < cells/4
        Lease O(n) scratch T; SCATTER_BY_CDF(A -> T, tb); REC_BUCKETS(T -> A)
    else:
        Lease O(n) scratch T; EXACT_HISTOGRAM_SORT(A, T, n)

procedure REC_BUCKETS(src, dst, m, depth):
    if m <= 32:                return FUSED_INSERTION_SORT(src -> dst)
    if MONOTONE_PROBE16(src):  return COPY_OR_REVERSE(src -> dst)
    if depth >= 6:             return std::sort(dst)
    if range < 4096:           return COUNTING_SORT(src -> dst)
    if m > 65536:              Sampled CDF partition + ping-pong (dst <-> src)
    else:                      Exact histogram merge into ~8-key buckets + ping-pong
```

---

## Complexity & Memory Model

| Metric | Detail |
| :--- | :--- |
| **Expected Time** | `O(n)` on continuous, skewed, heavy-duplicate, small-universe, and `<= 3%`-inversion scattered inputs; `O(n + k log k)` when `k <= n/2` elements are unsorted at either end. |
| **Worst-Case Time** | `O(n log n)` guaranteed via bounded recursion depth (`MAXD = 6`) falling back to `std::sort`. |
| **Shared Thread-Local Tables** | One `Workspace` instance (**524,400 bytes / 512.1 KiB**) shared per thread across all 6 numeric types (lazy-allocated only when `n > 256`). |
| **Scratch Buffer (`ScratchLease`)** | Single shared byte scratch per thread capped at **`32 MiB`** (`CDFSORT_TLS_SCRATCH_BYTES`), eliminating repeated page faults for `<= 32 MiB` arrays. Arrays above `32 MiB` (such as `10M` `64`-bit arrays = `80 MB`) allocate 64B- or 2 MiB-aligned `MADV_HUGEPAGE` memory scoped to the call and release it immediately on return. |
| **Zero- / Sub-Linear-Scratch Paths** | **0 bytes** heap scratch for `sorted`, `reverse`, `range < 4096`, and `<= 8192`-element tail merges; `O(tail)` for larger head/tail merges; `O(lt + gt)` (`~5%` on 95%-mode inputs) for dominant-mode inputs. |
| **Manual Reclaim & Tunables** | Call `cdfsort::release_scratch()` to free the calling thread's workspace and cached scratch buffer, or compile with `-DCDFSORT_TLS_SCRATCH_BYTES=0` for strict per-call release at all sizes. |

---

## Benchmark Results

Measured on an **Intel Core i5-8365U** (`AVX2`, Linux) with **GCC 16.2.1** (`-O3 -march=native`), **Clang 22.1.8**, and **Rust 1.100.0**. Every run checks full permutation and sortedness invariance. Because `10M` (`80 MB`) and `20M` (`160 MB`) `64`-bit arrays exceed the `32 MiB` `CDFSORT_TLS_SCRATCH_BYTES` cache, `cdfsort` allocates and releases per-call memory just like the baselines.

### 1. Industry Baselines (`n = 10,000,000` `uint64_t`, median ms)

![10M uint64 sorting benchmark comparison](assets/bench_10m_u64.svg)

From [results/bench_suites.txt](results/bench_suites.txt) (`make bench-suites`): `std::sort`, `pdqsort`, `BlockQuicksort`, `ska_sort`, `IPS⁴o`, `IPS²Ra`, `LearnedSort`, and Google Highway `vqsort` (`AVX2`).

| Distribution (`u64`) | `std::sort` | `pdqsort` | `ska_sort` | `ips4o` | `ips2ra` | `learned` | `vqsort` | `cdfsort` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `uniform` | 840.97 | 379.57 | 297.67 | 342.04 | 302.87 | 337.56 | **220.18** | 307.75 |
| `random_d20` | 291.53 | 86.92 | 155.02 | 56.09 | 46.82 | 325.32 | 55.81 | **35.45** |
| `random_p5` | 205.42 | 33.57 | 224.95 | 54.73 | 201.11 | 119.03 | **22.17** | 42.64 |
| `random_s95` | 379.73 | 339.70 | 309.13 | 258.96 | 276.48 | 304.47 | 221.26 | **55.52** |
| `unsorted_head_s95` | 375.43 | 311.78 | 304.29 | 244.99 | 296.42 | 284.67 | 229.78 | **60.63** |
| `random_z1` | 527.99 | 183.83 | 217.69 | 135.73 | 116.42 | 182.24 | **115.05** | 116.36 |
| `normal` | 523.28 | 213.25 | 233.56 | 200.11 | 137.59 | 259.33 | **113.19** | 165.92 |
| `lognormal` | 559.85 | 179.30 | 240.13 | 131.80 | **105.95** | 217.93 | 132.16 | 117.90 |
| `root_dups` | 556.66 | 157.94 | 186.69 | 112.84 | 78.74 | 194.56 | 109.36 | **40.26** |
| `outlier_sandwich` | 838.34 | 315.49 | 241.81 | 286.31 | 297.58 | 1129.21 | 215.78 | **135.98** |
| `sorted_1pct_swaps` | 195.79 | 161.33 | 261.72 | 234.58 | 159.21 | 241.50 | 225.64 | **49.63** |
| `sorted_runs_1k` | 675.06 | 371.87 | 299.73 | 311.67 | 284.13 | 45389.24 | **208.78** | 315.96 |
| `interleaved_asc_desc` | **157.68** | 203.43 | 264.45 | 263.15 | 175.67 | 220.25 | 208.06 | 174.04 |

### 2. Real-World Shuffled 20M SOSD Datasets (`uint64_t`, median ms)

![20M real-world SOSD sorting benchmarks](assets/bench_real_20m.svg)

From [results/bench_real_20m.txt](results/bench_real_20m.txt) (`make bench-real`): 20,000,000 keys from SOSD `books`, `fb`, and `osm`, deterministically shuffled (`--shuffle`) before sorting.

| Dataset (`20M` `u64`, shuffled) | `std::sort` | `pdqsort` | `ska_sort` | `ips4o` | `ips2ra` | `learned` | `vqsort` | `cdfsort` | vs `std::sort` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `books_20M` | 1893.38 | 767.59 | 669.15 | 653.16 | 609.36 | 614.56 | **434.71** | 774.04 | `2.45x` |
| `fb_20M` | 1970.79 | 756.34 | 762.40 | 616.43 | 580.61 | 785.80 | **430.40** | 862.34 | `2.29x` |
| `osm_20M` | 1686.99 | 786.10 | 666.65 | 642.19 | 551.78 | 849.10 | **413.62** | 732.17 | `2.30x` |

### 3. Hot vs. Cold Cache Scaling & Type Sweeps

![Criterion cold-cache scaling 10k to 1M](assets/bench_scaling_hot_cold.svg)

Full Criterion hot-cache vs. cold-cache scaling (`n = 100..1M`, vs Rust `ipnsort`, `vqsort`, `pdqsort`, `std::sort`), `u32`/`f64` `10M` runs (`f64/random_s95`: `72.53 ms` vs `216.31 ms` `vqsort` / `355.17 ms` `std::sort`; `u32/root_dups`: `20.52 ms` vs `48.85 ms` `vqsort`), and standalone `bench.cpp` results are tabulated in [results/SUMMARY.md](results/SUMMARY.md). On `1M` `u64` arrays (`make bench-rs`), hot vs. cold times differ by `< 2%` (`random`: `26.94 ms` hot vs `27.02 ms` cold; `random_s95`: `5.12 ms` hot vs `5.05 ms` cold).

---

## Verification Scorecard (`make test-all`)

| Suite | Coverage | Result | Log |
| :--- | :--- | :--- | :--- |
| GCC Release (`make test-gcc`) | CMake + CTest (`26.49s`) + `test_cdfsort 1500` (`12,000` checks + `totalOrder`) | **Passed** | [test_all.txt](results/test_all.txt) |
| Clang + ASan + UBSan + libFuzzer (`make test-clang`) | CTest (`24.82s`) + `ASan+UBSan` (`4,800` checks) + `libFuzzer` large (`445,391` runs, `-max_len=1M`) & deep (`413,302` runs, lowered thresholds) | **Passed** | [test_all.txt](results/test_all.txt) |
| Dual-Arch (`make test-arch`) | `x86_64` `-march=native` (`3,120`), `x86_64` no-AVX (`3,120`), `ARM64` `aarch64-linux-musl` under `qemu-aarch64` (`2,820`) | **Passed** | [test_all.txt](results/test_all.txt) |
| `Voultapher/sort-research-rs` (`make test-third-party`) | Rust FFI harness (`basic`, `int_edge`, `correct_i32_*`, `correct_u64_*`, `u32`/`i64`, `f32`/`f64` `total_cmp`, regressions) | **34 / 34 Passed (`0.42s`)** | [third_party_tests.txt](results/third_party_tests.txt) |
| `LearnedSort_tests` (`make test-third-party`) | GoogleTest suite at `TEST_SIZE = 1,000,000` across `double`, `int`, `unsigned`, `long`, `unsigned long` | **24 / 24 Passed (`7.54s`)** | [third_party_tests.txt](results/third_party_tests.txt) |

---

## When to Use `cdfsort` (and When Not To)

### Why use `cdfsort`
- **Beats SIMD and learned baselines where structure or extremes break them:** On nearly sorted arrays (`sorted_1pct_swaps`: `49.63 ms`), short unsorted suffixes/prefixes (`random_s95`: `55.52 ms`, `unsorted_head_s95`: `60.63 ms`), low distinct cardinality (`random_d20`: `35.45 ms`, `root_dups`: `40.26 ms`), and `outlier_sandwich` (`135.98 ms`), `cdfsort` outperforms `vqsort` (`2–4×`), `IPS⁴o` (`2–4.7×`), `IPS²Ra` (`1.9–5×`), `LearnedSort` (`4.7–9×`), and `std::sort` (`5.5–13.8×`) while avoiding the pathology where `LearnedSort` takes `45.4s` on `sorted_runs_1k`.
- **Zero-dependency C++17 portability without SIMD intrinsics:** Compiles cleanly on both `x86_64` (AVX2 or baseline no-AVX) and `ARM64` (`aarch64`), with strict-aliasing-safe IEEE-754 `totalOrder` floats and bounded per-thread scratch (`<= 32 MiB` TLS cache + `cdfsort::release_scratch()`).
- **Strong real-world speedup over `std::sort`:** `2.29–2.45×` faster than `std::sort` on shuffled 20M-key `books`, `fb`, and `osm` datasets (and ahead of `pdqsort` and `LearnedSort` on `osm_20M`).

### When to pick something else
- **Uniform random / shuffled random throughput on `x86_64`:** Hand-tuned AVX2/AVX-512 SIMD `vqsort` (`220 ms` at `10M` `u64`, `414–435 ms` on shuffled 20M SOSD) and `IPS²Ra` (`552–609 ms` on SOSD) are faster when keys have no dominant mode or near-order.
- **In-place `O(1)` extra RAM, stability, custom comparators, or small arrays (`n < 10k`):** Use `std::sort`, `pdqsort`, `rust_ipnsort`, or `std::stable_sort`.
- **Interleaved ascending/descending sequences (`interleaved_asc_desc`: `174.04 ms` vs `157.68 ms` `std::sort`):** In-place partitioning wins when allocating and scattering `O(n)` scratch outweighs comparison cost.
- **Hard constraints:** Unstable, single-threaded, primitive numeric types only; arrays larger than `2^32 - 1` elements fall back to `std::sort`.

## Citation

If you use `cdfsort` in academic work or benchmarks, please cite it via [CITATION.cff](CITATION.cff) or the Zenodo record:

```bibtex
@software{gaikwad_2026_cdfsort,
  author       = {Gaikwad, Yash},
  title        = {cdfsort: Empirical-CDF MSD Bucket Sort for Primitive Numeric Arrays},
  year         = 2026,
  publisher    = {Zenodo},
  version      = {v1.0.0},
  doi          = {10.5281/zenodo.24769858},
  url          = {https://doi.org/10.5281/zenodo.24769858}
}
```

## License

MIT — see [LICENSE](LICENSE).

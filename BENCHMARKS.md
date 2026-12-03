# External Benchmark & Verification Suites for `cdfsort`

All four external test and benchmark suites are reproducible from single `Makefile` commands once cloned via `make setup-third-party`:

1. **`Voultapher/sort-research-rs`** (`third_party/sort-research-rs`) — Rust `ipnsort`, `vqsort` FFI, `pdqsort`, `std::sort`, hot/cold cache Criterion harness, exhaustive pattern tests.
2. **`ips4o-benchmark-suite`** (`third_party/ips4o-benchmark-suite`, plus direct `ips4o` + `ips2ra` headers in `bench_suites`).
3. **`LearnedSort`** (`third_party/LearnedSort`) — 24 GoogleTest distribution tests (`CDFSORT_LEARNED_TEST.*`), `LearnedSort`, `ska_sort`, `BlockQuicksort`.
4. **Google Highway `vqsort`** (`third_party/highway`) — linked directly into `bench_suites` and `sort-research-rs`.

---

## Single-Command Makefile Targets

```bash
# Setup (optional — clones external repos / installs Zig ARM64 cross-compiler)
make setup-third-party   # Clones sort-research-rs, ips4o-benchmark-suite, LearnedSort, highway
make setup-cross         # Downloads Zig 0.17.1 into .tools/zig for ARM64 cross-compilation (needs qemu-aarch64)

# Unified & individual test targets
make test-gcc            # CMake + CTest + ./build-gcc/test_cdfsort 1500
make test-clang          # CMake + CTest + Clang ASan/UBSan + large/deep libFuzzer
make test-arch           # x86_64 (-march=native), x86_64 baseline (-mno-avx -mno-avx2), ARM64 (aarch64 via QEMU)
make test-third-party    # sort-research-rs (34 Rust FFI tests) + LearnedSort_tests (24 GTest cases @ 1M keys)
make test-all            # Runs test-gcc + test-clang + test-arch (+ test-third-party if third_party/ exists)

# Third-party benchmark targets
make bench-suites        # Synthetic scaling (u64 10k..10M; u32, f64 @ 10M) vs 8 baselines including vqsort/IPS4o/IPS2Ra/LearnedSort
make bench-real          # Shuffled real-world 20M SOSD datasets in data/*.sosd (OSM, Facebook, Books)
make bench-rs            # Criterion hot-cache vs cold-cache scaling (u64 100..1M) vs ipnsort, vqsort, pdqsort, std::sort
```

---

## Running Custom `bench_suites` Sweeps

`bench/bench_suites.cpp` links directly against Google Highway `hwy_contrib` (`hwy::VQSort`), `ips4o`, `ips2ra`, `learned_sort`, `pdqsort`, `ska_sort`, `BlockQuicksort`, `std::sort`, and `cdfsort`, verifying permutation and ordering after every timed run.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCDFSORT_BUILD_BENCH_SUITES=ON
cmake --build build -j --target bench_suites

# Synthetic scaling
./build/bench_suites --sizes 10000,100000,1000000,10000000 --type u64 --dist default --reps 3

# Shuffled real-world SOSD datasets (--format sosd | bin | text)
./build/bench_suites --dataset data/osm_20M.sosd --format sosd --shuffle --type u64 --reps 3
./build/bench_suites --dataset data/fb_20M.sosd --format sosd --shuffle --type u64 --reps 3
./build/bench_suites --dataset data/books_20M.sosd --format sosd --shuffle --type u64 --reps 3
```

Binary SOSD files (`uint64_t` element count header followed by raw keys) are also supported via `--format sosd`, and headerless raw binaries via `--format bin`.

---

## Licensing Note for External Suites

`cdfsort` itself ([include/cdfsort.hpp](include/cdfsort.hpp), [tests/](tests/), [bench/bench.cpp](bench/bench.cpp)) is original code released under the **MIT License**. External repositories downloaded by `make setup-third-party` into `third_party/` (gitignored) carry their own upstream licenses (`GPLv3` for `LearnedSort` and `ips4o-benchmark-suite`, `Apache-2.0` / `BSD-3-Clause` for Google `highway`, and `Apache-2.0` for `sort-research-rs`). `bench/bench_suites.cpp` only links against those libraries when explicitly enabled with `-DCDFSORT_BUILD_BENCH_SUITES=ON`.

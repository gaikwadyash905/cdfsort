# Test & Benchmark Results Summary

Host: Intel Core i5-8365U (`AVX2`, Linux), GCC 16.2.1 (`-O3 -march=native`), Clang 22.1.8 (`ASan + UBSan + libFuzzer`), Rust `1.100.0`, Zig `0.17.1` (`aarch64-linux-musl` + `qemu-aarch64`).

## Verification Matrix (`make test-all`)

| Target / File | Command & Scope | Outcome |
| :--- | :--- | :--- |
| `make test-all` ([test_all.txt](test_all.txt)) | Full unified run (`test-gcc` + `test-clang` + `test-arch` + `test-third-party`) | **Exited 0** |
| `make test-gcc` ([test_all.txt](test_all.txt)) | GCC 16.2.1 CTest (`26.49s`) + Release (`12,000` fuzz + regressions + IEEE-754 `totalOrder`) | **Passed** |
| `make test-clang` ([test_all.txt](test_all.txt)) | Clang 22.1.8 CTest (`24.82s`) + `ASan+UBSan` (`4,800` checks) + `libFuzzer` large (`445,391` runs, `-max_len=1M`) & deep (`413,302` runs, lowered thresholds) | **Passed** |
| `make test-arch` ([test_all.txt](test_all.txt)) | Dual-architecture: `x86_64` `-march=native` (`3,120`), `x86_64` `-mno-avx -mno-avx2` (`3,120`), `ARM64` `aarch64-linux-musl` under `qemu-aarch64` (`2,820`) | **Passed** |
| `make test-third-party` ([third_party_tests.txt](third_party_tests.txt)) | `Voultapher/sort-research-rs` (`cargo test --test cdfsort_test`) | **34 / 34 Passed (`0.42s`)** |
| `make test-third-party` ([third_party_tests.txt](third_party_tests.txt)) | `LearnedSort_tests` (`--gtest_filter="CDFSORT_LEARNED_TEST.*" --test_size=1000000`) | **24 / 24 Passed (`7.54s`)** |

---

## Third-Party Baseline Benchmark (`n = 10,000,000`, `uint64_t`, median ms)

From [bench_suites.txt](bench_suites.txt) (`--reps 3`, every run verified): `std::sort`, `pdqsort`, `BlockQuicksort`, `ska_sort`, `IPS⁴o`, `IPS²Ra`, `LearnedSort`, and Google Highway `vqsort` (`AVX2`).

| Distribution (`u64`) | `std::sort` | `pdqsort` | `blockq` | `ska_sort` | `ips4o` | `ips2ra` | `learned` | `vqsort` | `cdfsort` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `uniform` | 840.97 | 379.57 | 372.81 | 297.67 | 342.04 | 302.87 | 337.56 | **220.18** | 307.75 |
| `random_d20` | 291.53 | 86.92 | 127.09 | 155.02 | 56.09 | 46.82 | 325.32 | 55.81 | **35.45** |
| `random_p5` | 205.42 | 33.57 | 71.42 | 224.95 | 54.73 | 201.11 | 119.03 | **22.17** | 42.64 |
| `random_s95` | 379.73 | 339.70 | 315.65 | 309.13 | 258.96 | 276.48 | 304.47 | 221.26 | **55.52** |
| `unsorted_head_s95` | 375.43 | 311.78 | 319.06 | 304.29 | 244.99 | 296.42 | 284.67 | 229.78 | **60.63** |
| `random_z1` | 527.99 | 183.83 | 201.17 | 217.69 | 135.73 | 116.42 | 182.24 | **115.05** | 116.36 |
| `normal` | 523.28 | 213.25 | 251.05 | 233.56 | 200.11 | 137.59 | 259.33 | **113.19** | 165.92 |
| `lognormal` | 559.85 | 179.30 | 222.16 | 240.13 | 131.80 | **105.95** | 217.93 | 132.16 | 117.90 |
| `root_dups` | 556.66 | 157.94 | 185.48 | 186.69 | 112.84 | 78.74 | 194.56 | 109.36 | **40.26** |
| `outlier_sandwich` | 838.34 | 315.49 | 367.88 | 241.81 | 286.31 | 297.58 | 1129.21 | 215.78 | **135.98** |
| `sorted_1pct_swaps` | 195.79 | 161.33 | 182.31 | 261.72 | 234.58 | 159.21 | 241.50 | 225.64 | **49.63** |
| `sorted_runs_1k` | 675.06 | 371.87 | 381.37 | 299.73 | 311.67 | 284.13 | 45389.24 | **208.78** | 315.96 |
| `interleaved_asc_desc` | **157.68** | 203.43 | 217.52 | 264.45 | 263.15 | 175.67 | 220.25 | 208.06 | 174.04 |

### `uint32_t` and `double` (`n = 10,000,000`, median ms)

| Type / Distribution | `std::sort` | `pdqsort` | `ska_sort` | `ips4o` | `ips2ra` | `vqsort` | `cdfsort` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `u32/uniform` | 739.56 | 347.43 | 283.76 | 312.98 | 303.04 | **78.40** | 233.36 |
| `u32/random_d20` | 268.71 | 62.22 | 74.94 | 43.42 | 40.75 | 30.20 | **21.81** |
| `u32/random_s95` | 915.08 | 315.91 | 275.06 | 217.03 | 230.17 | 95.77 | **34.93** |
| `u32/root_dups` | 456.50 | 123.74 | 80.55 | 95.69 | 70.68 | 48.85 | **20.52** |
| `u32/pareto` | 563.96 | 171.31 | 137.99 | 152.49 | 123.65 | **74.84** | 107.28 |
| `f64/uniform` | 911.44 | 444.15 | 333.81 | 408.12 | 290.29 | **203.39** | 279.96 |
| `f64/random_s95` | 355.17 | 373.78 | 301.21 | 291.52 | 277.84 | 216.31 | **72.53** |
| `f64/lognormal` | 986.91 | 538.03 | 361.75 | 369.15 | 334.74 | **225.68** | 309.63 |
| `f64/pareto` | 877.06 | 449.21 | 365.61 | 349.22 | 328.46 | **206.37** | 306.56 |

---

## Real-World Shuffled 20M SOSD Datasets (`make bench-real`, `uint64_t`)

From [bench_real_20m.txt](bench_real_20m.txt): first 20,000,000 keys of SOSD `books`, `fb`, and `osm`, deterministically shuffled (`--shuffle`) prior to each run (`std::sort` speedup shown in parentheses).

| Dataset (`20M` `u64`, shuffled) | `std::sort` | `pdqsort` | `ska_sort` | `ips4o` | `ips2ra` | `learned` | `vqsort` | `cdfsort` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `books_20M.sosd_shuf` | 1893.38 | 767.59 | 669.15 | 653.16 | 609.36 | 614.56 | **434.71** | 774.04 (`2.45x`) |
| `fb_20M.sosd_shuf` | 1970.79 | 756.34 | 762.40 | 616.43 | 580.61 | 785.80 | **430.40** | 862.34 (`2.29x`) |
| `osm_20M.sosd_shuf` | 1686.99 | 786.10 | 666.65 | 642.19 | 551.78 | 849.10 | **413.62** | 732.17 (`2.30x`) |

---

## Criterion Hot vs. Cold Cache Scaling (`make bench-rs`, `uint64_t`)

From [sort_research_rs_bench.txt](sort_research_rs_bench.txt) (`Voultapher/sort-research-rs`, Criterion medians).

| Distribution | `n` | Mode | `rust_ipnsort` | `cpp_std_sys` | `cpp_pdqsort` | `cpp_vqsort` | `cpp_cdfsort` |
| :--- | ---: | :--- | ---: | ---: | ---: | ---: | ---: |
| `random` | `100` | `cold` | `1.17 us` | `2.60 us` | `2.28 us` | **`955 ns`** | `2.67 us` |
| `random` | `10,000` | `cold` | `128.1 us` | `454.3 us` | `221.6 us` | **`120.8 us`** | `218.5 us` |
| `random` | `100,000` | `cold` | `1.65 ms` | `5.57 ms` | `2.55 ms` | **`1.31 ms`** | `2.70 ms` |
| `random` | `1,000,000` | `cold` | `20.05 ms` | `65.25 ms` | `29.01 ms` | **`15.53 ms`** | `27.02 ms` |
| `random` | `1,000,000` | `hot` | `19.91 ms` | `64.54 ms` | `28.85 ms` | **`15.63 ms`** | `26.94 ms` |
| `random_d20` | `1,000,000` | `cold` | `5.57 ms` | `25.38 ms` | `6.47 ms` | **`4.24 ms`** | `9.39 ms` |
| `random_s95` | `10,000` | `cold` | `129.0 us` | `301.3 us` | `176.3 us` | `111.2 us` | **`30.91 us`** |
| `random_s95` | `100,000` | `cold` | `1.65 ms` | `3.35 ms` | `2.09 ms` | `1.32 ms` | **`341.7 us`** |
| `random_s95` | `1,000,000` | `cold` | `21.24 ms` | `40.93 ms` | `25.02 ms` | `16.45 ms` | **`5.05 ms`** |
| `random_s95` | `1,000,000` | `hot` | `21.62 ms` | `42.34 ms` | `25.34 ms` | `17.04 ms` | **`5.12 ms`** |
| `random_z1` | `1,000,000` | `cold` | `14.10 ms` | `48.98 ms` | `17.85 ms` | **`10.75 ms`** | `16.27 ms` |

---

## Standalone Benchmark (`bench.cpp`, `n = 10,000,000` `int64_t`)

From [core_bench_10m.txt](core_bench_10m.txt) (`bench_cdfsort 10000000`, verified on every run). Arrays above `32 MiB` bypass the TLS cache (`CDFSORT_TLS_SCRATCH_BYTES`) and allocate per call just like `lsd11_fair` and `msd8_fair`.

| Distribution (`int64_t`) | `std::sort` | `lsd11_fair` | `msd8_fair` | `cdfsort` | vs `std::sort` |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `uniform_64bit` | 800.4 | 381.9 | **335.1** | 379.7 | `2.11x` |
| `timestamps_ns` | 783.4 | 355.8 | **350.8** | 386.8 | `2.03x` |
| `normal` | 782.1 | **351.4** | 380.9 | 406.2 | `1.93x` |
| `zipf_1.2` | 339.2 | **200.0** | 344.6 | 244.4 | `1.39x` |
| `outlier_sandwich` | 736.4 | 344.8 | 385.4 | **320.4** | `2.30x` |
| `random_p5` | 203.1 | 377.2 | 381.1 | **63.6** | `3.20x` |
| `random_d20` | 302.3 | 211.9 | 333.7 | **43.0** | `7.04x` |
| `sorted` | 163.0 | 423.2 | **11.2** | 13.1 | `12.44x` |
| `sorted_1pct_swaps` | 175.7 | 438.4 | 378.6 | **50.6** | `3.47x` |
| `interleaved` | **164.4** | 281.0 | 360.6 | 553.9 | **`0.30x`** |

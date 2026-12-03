CXX          ?= g++
CXXFLAGS     ?= -O3 -march=native -std=c++17 -Wall -Wextra -Wno-unused-function -Iinclude
FUZZ_TIME    ?= 15
QEMU_AARCH64 ?= $(shell command -v qemu-aarch64 2>/dev/null || command -v qemu-aarch64-static 2>/dev/null)
ZIG          ?= $(if $(wildcard .tools/zig/zig),.tools/zig/zig,$(shell command -v zig 2>/dev/null))
AARCH64_CXX  ?= $(shell command -v aarch64-linux-gnu-g++ 2>/dev/null)

all: bench_cdfsort test_cdfsort

test_cdfsort: tests/test_cdfsort.cpp include/cdfsort.hpp
	$(CXX) -O2 -march=native -std=c++17 -Wall -Wextra -Wno-unused-function -Iinclude -o $@ tests/test_cdfsort.cpp

bench_cdfsort: bench/bench.cpp include/cdfsort.hpp
	$(CXX) $(CXXFLAGS) -o $@ bench/bench.cpp

test: test_cdfsort
	./test_cdfsort 1500

sanitize: tests/test_cdfsort.cpp include/cdfsort.hpp
	$(CXX) -O1 -g -std=c++17 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-function -Iinclude -o test_cdfsort_asan tests/test_cdfsort.cpp
	./test_cdfsort_asan 300

fuzz: tests/fuzz_cdfsort.cpp include/cdfsort.hpp
	mkdir -p build fuzz_corpus fuzz_corpus_deep
	clang++ -O2 -g -fsanitize=fuzzer,address,undefined -std=c++17 -Iinclude tests/fuzz_cdfsort.cpp -o build/fuzz_cdfsort
	./build/fuzz_cdfsort fuzz_corpus -max_len=1048576 -max_total_time=$(FUZZ_TIME)
	clang++ -O2 -g -fsanitize=fuzzer,address,undefined -std=c++17 -Iinclude -DCDFSORT_INS_N=4 -DCDFSORT_MODEL_N=256 -DCDFSORT_BMAX=32 -DCDFSORT_COUNT_MAX=64 tests/fuzz_cdfsort.cpp -o build/fuzz_cdfsort_deep
	./build/fuzz_cdfsort_deep fuzz_corpus_deep -max_len=65536 -max_total_time=$(FUZZ_TIME)

bench: bench_cdfsort
	./bench_cdfsort

# Compiler suites (GCC and Clang)
test-gcc:
	cmake -B build-gcc -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release
	cmake --build build-gcc -j4
	ctest --test-dir build-gcc --output-on-failure
	./build-gcc/test_cdfsort 1500

test-clang:
	cmake -B build-clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
	cmake --build build-clang -j4
	ctest --test-dir build-clang --output-on-failure
	$(MAKE) CXX=clang++ sanitize
	$(MAKE) fuzz

# Dual CPU architecture test (native x86_64 baseline+native AND cross-compiled ARM64 AArch64 via QEMU)
test-arch:
	mkdir -p build
	@echo "== Architecture 1a: $$(uname -m) (-march=native) =="
	$(CXX) -O2 -march=native -std=c++17 -Iinclude -o build/test_cdfsort_native tests/test_cdfsort.cpp
	./build/test_cdfsort_native 100 100000
	@echo "== Architecture 1b: x86_64 baseline (no AVX) =="
	$(CXX) -O2 -march=x86-64 -mno-avx -mno-avx2 -std=c++17 -Iinclude -o build/test_cdfsort_x86_base tests/test_cdfsort.cpp
	./build/test_cdfsort_x86_base 100 100000
	@echo "== Architecture 2: ARM64 (aarch64) =="
	@if [ -n "$(AARCH64_CXX)" ] && [ -n "$(QEMU_AARCH64)" ]; then \
		$(AARCH64_CXX) -O2 -static -std=c++17 -Iinclude -o build/test_cdfsort_aarch64 tests/test_cdfsort.cpp && \
		file build/test_cdfsort_aarch64 && \
		$(QEMU_AARCH64) build/test_cdfsort_aarch64 50 100000; \
	elif [ -n "$(ZIG)" ] && [ -n "$(QEMU_AARCH64)" ]; then \
		$(ZIG) c++ -target aarch64-linux-musl -O2 -std=c++17 -Iinclude -o build/test_cdfsort_aarch64 tests/test_cdfsort.cpp && \
		file build/test_cdfsort_aarch64 && \
		$(QEMU_AARCH64) build/test_cdfsort_aarch64 50 100000; \
	else \
		echo "Install aarch64-linux-gnu-g++ or run 'make setup-cross' + install qemu-aarch64 to execute ARM64 binaries."; \
		exit 1; \
	fi

setup-cross:
	mkdir -p .tools
	curl -fsSL https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz -o .tools/zig.tar.xz
	tar -xf .tools/zig.tar.xz -C .tools
	mv .tools/zig-x86_64-linux-0.17.1 .tools/zig
	rm -f .tools/zig.tar.xz
	.tools/zig/zig version

setup-third-party:
	mkdir -p third_party
	@test -d third_party/sort-research-rs || git clone --depth 1 https://github.com/Voultapher/sort-research-rs.git third_party/sort-research-rs
	@test -d third_party/ips4o-benchmark-suite || (git clone --depth 1 https://github.com/ips4o/ips4o-benchmark-suite.git third_party/ips4o-benchmark-suite && git -C third_party/ips4o-benchmark-suite submodule update --init --depth 1 extern/ips4o_journal extern/ips2ra_journal extern/tbb && git -C third_party/ips4o-benchmark-suite/extern/ips2ra_journal submodule update --init --depth 1 extern/tlx)
	@test -d third_party/LearnedSort || (git clone --depth 1 https://github.com/anikristo/LearnedSort.git third_party/LearnedSort && git -C third_party/LearnedSort submodule update --init --depth 1)
	@test -d third_party/highway || git clone --depth 1 https://github.com/google/highway.git third_party/highway

# Third-party suites (Voultapher/sort-research-rs, LearnedSort, ips4o, Google Highway vqsort)
test-third-party:
	RUSTC_BOOTSTRAP=1 cargo test --offline --release \
		--manifest-path third_party/sort-research-rs/Cargo.toml \
		--features cpp_cdfsort --test cdfsort_test
	cmake -B third_party/LearnedSort/build -S third_party/LearnedSort \
		-DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
		-DCMAKE_CXX_FLAGS="-include cstdint -include algorithm"
	cmake --build third_party/LearnedSort/build -j4 --target LearnedSort_tests
	./third_party/LearnedSort/build/bin/LearnedSort_tests \
		--gtest_filter="CDFSORT_LEARNED_TEST.*" --test_size=1000000

bench-suites:
	cmake -B build -DCMAKE_BUILD_TYPE=Release -DCDFSORT_BUILD_BENCH_SUITES=ON
	cmake --build build -j4 --target bench_suites
	./build/bench_suites --sizes 10000,100000,1000000,10000000 --type u64 --dist uniform,random_d20,random_p5,random_s95,unsorted_head_s95,random_z1,normal,lognormal,root_dups,outlier_sandwich,sorted_1pct_swaps,sorted_runs_1k,interleaved_asc_desc --reps 3
	./build/bench_suites --size 10000000 --type u32,f64 --dist uniform,random_d20,random_p5,random_s95,random_z1,normal,lognormal,root_dups,outlier_sandwich,pareto --algos std::sort,pdqsort,ska_sort,ips4o,ips2ra,vqsort,cdfsort --reps 3

bench-real:
	cmake -B build -DCMAKE_BUILD_TYPE=Release -DCDFSORT_BUILD_BENCH_SUITES=ON
	cmake --build build -j4 --target bench_suites
	@for ds in data/*.sosd; do \
		echo "== Dataset: $$ds (shuffled) =="; \
		./build/bench_suites --dataset "$$ds" --format sosd --shuffle --type u64 --algos std::sort,pdqsort,ska_sort,ips4o,ips2ra,learned,vqsort,cdfsort --reps 3; \
	done

bench-rs:
	BENCH_REGEX="(cpp_cdfsort|cpp_vqsort|cpp_pdqsort_unstable|cpp_std_sys_unstable|rust_ipnsort_unstable)-(hot|cold)-u64-(random|random_d20|random_s95|random_z1)-(100|10000|100000|1000000)$$" \
	RUSTC_BOOTSTRAP=1 cargo bench --offline \
		--manifest-path third_party/sort-research-rs/Cargo.toml \
		--features "cpp_cdfsort,cold_benchmarks,cpp_pdqsort,cpp_std_sys,cpp_vqsort" \
		--bench bench -- --noplot --warm-up-time 1 --measurement-time 1 --sample-size 10

test-all: test-gcc test-clang test-arch
	@if [ -d third_party/sort-research-rs ] && [ -d third_party/LearnedSort ]; then \
		$(MAKE) test-third-party; \
	else \
		echo "Note: third_party/ not cloned; skipping external suites."; \
	fi

clean:
	rm -rf test_cdfsort test_cdfsort_asan bench_cdfsort fuzz_cdfsort build build-gcc build-clang fuzz_corpus fuzz_corpus_deep

.PHONY: all test sanitize fuzz bench test-gcc test-clang test-arch setup-cross setup-third-party test-third-party bench-suites bench-real bench-rs test-all clean

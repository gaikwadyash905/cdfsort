// Standalone libFuzzer + ASan/UBSan harness for cdfsort.
// Build (default thresholds + large inputs):
//   clang++ -O2 -g -fsanitize=fuzzer,address,undefined -std=c++17 -Iinclude \
//     tests/fuzz_cdfsort.cpp -o build/fuzz_cdfsort
//   ./build/fuzz_cdfsort fuzz_corpus -max_len=1048576 -max_total_time=20
//
// Build (lowered thresholds to stress deep partitioning on smaller buffers):
//   clang++ -O2 -g -fsanitize=fuzzer,address,undefined -std=c++17 -Iinclude \
//     -DCDFSORT_INS_N=4 -DCDFSORT_MODEL_N=256 -DCDFSORT_BMAX=32 -DCDFSORT_COUNT_MAX=64 \
//     tests/fuzz_cdfsort.cpp -o build/fuzz_cdfsort_deep
//   ./build/fuzz_cdfsort_deep fuzz_corpus -max_len=65536 -max_total_time=15
#include "cdfsort.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

template <class T>
void check_int(const uint8_t* data, size_t size) {
  const size_t n = size / sizeof(T);
  std::vector<T> v(n);
  if (n > 0) std::memcpy(v.data(), data, n * sizeof(T));
  std::vector<T> ref = v;
  std::sort(ref.begin(), ref.end());
  cdfsort::sort(v.data(), v.size());
  if (v != ref) __builtin_trap();
}

uint32_t f32_key(float x) {
  uint32_t u;
  std::memcpy(&u, &x, 4);
  return u ^ ((uint32_t)(static_cast<int32_t>(u) >> 31) | 0x80000000u);
}

uint64_t f64_key(double x) {
  uint64_t u;
  std::memcpy(&u, &x, 8);
  return u ^ ((uint64_t)(static_cast<int64_t>(u) >> 63) | 0x8000000000000000ull);
}

void check_f32(const uint8_t* data, size_t size) {
  const size_t n = size / sizeof(float);
  std::vector<float> v(n);
  if (n > 0) std::memcpy(v.data(), data, n * sizeof(float));
  std::vector<uint32_t> ref(n);
  for (size_t i = 0; i < n; ++i) ref[i] = f32_key(v[i]);
  std::sort(ref.begin(), ref.end());
  cdfsort::sort(v.data(), v.size());
  for (size_t i = 0; i < n; ++i) {
    if (f32_key(v[i]) != ref[i]) __builtin_trap();
  }
}

void check_f64(const uint8_t* data, size_t size) {
  const size_t n = size / sizeof(double);
  std::vector<double> v(n);
  if (n > 0) std::memcpy(v.data(), data, n * sizeof(double));
  std::vector<uint64_t> ref(n);
  for (size_t i = 0; i < n; ++i) ref[i] = f64_key(v[i]);
  std::sort(ref.begin(), ref.end());
  cdfsort::sort(v.data(), v.size());
  for (size_t i = 0; i < n; ++i) {
    if (f64_key(v[i]) != ref[i]) __builtin_trap();
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) return 0;
  const uint8_t sel = data[0] % 6;
  const uint8_t* payload = data + 1;
  const size_t plen = size - 1;
  switch (sel) {
    case 0: check_int<int32_t>(payload, plen); break;
    case 1: check_int<uint32_t>(payload, plen); break;
    case 2: check_int<int64_t>(payload, plen); break;
    case 3: check_int<uint64_t>(payload, plen); break;
    case 4: check_f32(payload, plen); break;
    case 5: check_f64(payload, plen); break;
  }
  return 0;
}

// libFuzzer harness for the flow cytometry reader (src/formats/fcs.cpp).
//
//   cmake -S . -B build-fuzz -DVV_BUILD_FUZZERS=ON \
//     -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
//   cmake --build build-fuzz -j"$(nproc)" --target fuzz_fcs
//   ./build-fuzz/fuzz_fcs -max_total_time=60 <corpus>
#include "vv/vvfuzz.hpp"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    source_fuzz_one("fcs", data, size);
    return 0;
}

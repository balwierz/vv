// libFuzzer harness for the PLINK 1 genotype reader (src/formats/plink.cpp),
// a .bed with its .fam and .bim (plink_fuzz_one, src/core/open.cpp).
//
//   cmake -S . -B build-fuzz -DVV_BUILD_FUZZERS=ON \
//     -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
//   cmake --build build-fuzz -j"$(nproc)" --target fuzz_plink
//   ./build-fuzz/fuzz_plink -max_total_time=60 <corpus>
// A seed: two bytes with the sizes of the .fam and the .bim / 4, the .fam, the .bim, the .bed.
#include "vv/vvfuzz.hpp"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    plink_fuzz_one(data, size);
    return 0;
}

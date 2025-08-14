#include "somnia/lib/blake.h"
#include "somnia/lib/int256.h"

// Loading blake from https://github.com/BLAKE3-team/BLAKE3/blob/master/c/blake3.c

extern "C" {

// Include the source.
#include <blake3.c>

#ifndef __AVX2__
#include <blake3_portable.c>
#endif

// Avoid dynamic dispatch.
// From https://github.com/BLAKE3-team/BLAKE3/blob/master/c/blake3_dispatch.c
void blake3_compress_in_place(uint32_t cv[8], const uint8_t block[BLAKE3_BLOCK_LEN],
                              uint8_t block_len, uint64_t counter, uint8_t flags) {
#ifdef __AVX2__
  blake3_compress_in_place_sse41(cv, block, block_len, counter, flags);
#else
  blake3_compress_in_place_portable(cv, block, block_len, counter, flags);
#endif
}

void blake3_compress_xof(const uint32_t cv[8], const uint8_t block[BLAKE3_BLOCK_LEN],
                         uint8_t block_len, uint64_t counter, uint8_t flags, uint8_t out[64]) {
#ifdef __AVX2__
  blake3_compress_xof_sse41(cv, block, block_len, counter, flags, out);
#else
  blake3_compress_xof_portable(cv, block, block_len, counter, flags, out);
#endif
}

void blake3_hash_many(const uint8_t* const* inputs, size_t num_inputs, size_t blocks,
                      const uint32_t key[8], uint64_t counter, bool increment_counter,
                      uint8_t flags, uint8_t flags_start, uint8_t flags_end, uint8_t* out) {
#ifdef __AVX2__
  blake3_hash_many_avx2(inputs, num_inputs, blocks, key, counter, increment_counter, flags,
                        flags_start, flags_end, out);
#else
  blake3_hash_many_portable(inputs, num_inputs, blocks, key, counter, increment_counter, flags,
                            flags_start, flags_end, out);
#endif
}

// The dynamically detected SIMD degree of the current platform.
size_t blake3_simd_degree(void) {
#ifdef __AVX2__
  return 8;
#else
  return 1;
#endif
}
}

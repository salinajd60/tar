#include "somnia/lib/blake_two.h"
#include <blake2b.c>

using namespace somnia;

// Refer to https://github.com/BLAKE2/BLAKE2/blob/master/sse/blake2b.c#L151 for reference
// implementation. We can't use the compress within the Blake2 library because the opcode will
// provide us with the number of rounds to execute when compressing.  The Blake2 library
// compressiom routine will always perform 12 rounds because that library is exposing hashing
// routines, not compression routines, on its public interface. All macros used within this routine
// are supplied by the blake2 library.
void BLAKE2::Compress(std::array<std::uint64_t, 8>& h, const std::array<std::uint64_t, 16>& m,
                      const std::array<std::uint64_t, 2>& t, bool final, std::uint32_t rounds) {
  const std::uint8_t* block = reinterpret_cast<const std::uint8_t*>(m.data());
  // Blake2b is 64bit aligned.
  // array has the following elements [last block, last node]
  // last node does not appear to be in use for compression
  uint64_t f[2] = {final ? static_cast<std::uint64_t>(-1) : 0, 0};

  __m128i row1l, row1h;
  __m128i row2l, row2h;
  __m128i row3l, row3h;
  __m128i row4l, row4h;
  __m128i b0, b1;
  __m128i t0, t1;
#if defined(HAVE_SSSE3) && !defined(HAVE_XOP)
  const __m128i r16 = _mm_setr_epi8(2, 3, 4, 5, 6, 7, 0, 1, 10, 11, 12, 13, 14, 15, 8, 9);
  const __m128i r24 = _mm_setr_epi8(3, 4, 5, 6, 7, 0, 1, 2, 11, 12, 13, 14, 15, 8, 9, 10);
#endif
#if defined(HAVE_SSE41)
  const __m128i m0 = LOADU(block + 00);
  const __m128i m1 = LOADU(block + 16);
  const __m128i m2 = LOADU(block + 32);
  const __m128i m3 = LOADU(block + 48);
  const __m128i m4 = LOADU(block + 64);
  const __m128i m5 = LOADU(block + 80);
  const __m128i m6 = LOADU(block + 96);
  const __m128i m7 = LOADU(block + 112);
#else
  const uint64_t m0 = load64(block + 0 * sizeof(uint64_t));
  const uint64_t m1 = load64(block + 1 * sizeof(uint64_t));
  const uint64_t m2 = load64(block + 2 * sizeof(uint64_t));
  const uint64_t m3 = load64(block + 3 * sizeof(uint64_t));
  const uint64_t m4 = load64(block + 4 * sizeof(uint64_t));
  const uint64_t m5 = load64(block + 5 * sizeof(uint64_t));
  const uint64_t m6 = load64(block + 6 * sizeof(uint64_t));
  const uint64_t m7 = load64(block + 7 * sizeof(uint64_t));
  const uint64_t m8 = load64(block + 8 * sizeof(uint64_t));
  const uint64_t m9 = load64(block + 9 * sizeof(uint64_t));
  const uint64_t m10 = load64(block + 10 * sizeof(uint64_t));
  const uint64_t m11 = load64(block + 11 * sizeof(uint64_t));
  const uint64_t m12 = load64(block + 12 * sizeof(uint64_t));
  const uint64_t m13 = load64(block + 13 * sizeof(uint64_t));
  const uint64_t m14 = load64(block + 14 * sizeof(uint64_t));
  const uint64_t m15 = load64(block + 15 * sizeof(uint64_t));
#endif
  row1l = LOADU(&h[0]);
  row1h = LOADU(&h[2]);
  row2l = LOADU(&h[4]);
  row2h = LOADU(&h[6]);
  row3l = LOADU(&blake2b_IV[0]);
  row3h = LOADU(&blake2b_IV[2]);
  row4l = _mm_xor_si128(LOADU(&blake2b_IV[4]), LOADU(&t[0]));
  row4h = _mm_xor_si128(LOADU(&blake2b_IV[6]), LOADU(&f[0]));

  std::uint32_t chunks = rounds / 10;
  for (auto i = std::uint32_t{0}; i < chunks; ++i) {
    // Because the macros are stamping out functions to invoke based on the macro
    // parameter, we can't pass something like `i`.  We need
    // to use a number between 0 and 11.  Luckily the number of rounds
    // of compression for this precompile is 10.
    ROUND(0);
    ROUND(1);
    ROUND(2);
    ROUND(3);
    ROUND(4);
    ROUND(5);
    ROUND(6);
    ROUND(7);
    ROUND(8);
    ROUND(9);
  }

  // Complete the rounds that didn't fill out a chunk.
  std::uint32_t left = rounds - (chunks * 10);
  switch (left) {
  case 8:
    ROUND(0);
    ROUND(1);
    ROUND(2);
    ROUND(3);
    ROUND(4);
    ROUND(5);
    ROUND(6);
    ROUND(7);
    break;
  case 7:
    ROUND(0);
    ROUND(1);
    ROUND(2);
    ROUND(3);
    ROUND(4);
    ROUND(5);
    ROUND(6);
    break;
  case 6:
    ROUND(0);
    ROUND(1);
    ROUND(2);
    ROUND(3);
    ROUND(4);
    ROUND(5);
    break;
  case 5:
    ROUND(0);
    ROUND(1);
    ROUND(2);
    ROUND(3);
    ROUND(4);
    break;
  case 4:
    ROUND(0);
    ROUND(1);
    ROUND(2);
    ROUND(3);
    break;
  case 3:
    ROUND(0);
    ROUND(1);
    ROUND(2);
    break;
  case 2:
    ROUND(0);
    ROUND(1);
    break;
  case 1:
    ROUND(0);
    break;
  }

  row1l = _mm_xor_si128(row3l, row1l);
  row1h = _mm_xor_si128(row3h, row1h);
  STOREU(&h[0], _mm_xor_si128(LOADU(&h[0]), row1l));
  STOREU(&h[2], _mm_xor_si128(LOADU(&h[2]), row1h));
  row2l = _mm_xor_si128(row4l, row2l);
  row2h = _mm_xor_si128(row4h, row2h);
  STOREU(&h[4], _mm_xor_si128(LOADU(&h[4]), row2l));
  STOREU(&h[6], _mm_xor_si128(LOADU(&h[6]), row2h));
}
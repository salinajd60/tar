#pragma once

#include "somnia/lib/common.h"

namespace somnia {

class ZstdCompression;
class ZstdOutputBuffer;

using ZstdDictionaryId = std::uint32_t;

Optional<ZstdDictionaryId> GetZstdFrameDictionaryId(ByteSpanConst sequence);

class ZstdDictionary {
public:
  struct TrainingParameters {
    ZstdDictionaryId Id;
    int CompressionLevel;
    std::size_t DictionarySize;
  };

  static constexpr ZstdDictionaryId kUntrainedId = 0;
  static constexpr ZstdDictionaryId kMaxOneByteId = 255;

  static Optional<ZstdDictionary> Train(const TrainingParameters& parameters,
                                        ByteSpanConst flat_sample_buffer,
                                        Span<const std::size_t> sizes);

  static Optional<ZstdDictionary> Load(int compression_level, ByteSpanConst data);

  ZstdDictionary(ZstdDictionary&&);
  ZstdDictionary& operator=(ZstdDictionary&&);
  bool operator==(const ZstdDictionary& other);
  ~ZstdDictionary();

  ZstdDictionaryId Id() const;
  int CompressionLevel() const;
  ByteSpanConst Data() const;

private:
  ZstdDictionary();

  struct ZstdDictionaryImpl;
  friend ZstdCompression;
  std::unique_ptr<ZstdDictionaryImpl> impl;
};

// A wrapper around the zstd library from https://github.com/facebook/zstd. This wrapper is
// specialised for compressing and decompressing data that is small enough to fit comfortably in
// memory (e.g. network packets) rather than data that's too large to fit in memory (e.g. large
// files), for which a streaming interface would be more sensible.
class ZstdCompression {
public:
  enum class Mode {
    // In stateless mode, data is de/compressed independently of any previous data. Any compressor
    // can decompress data compressed by any other compressor, regardless of the sequence in which
    // compressed data is fed in (modulo using the same dictionary, if any). This mode is useful for
    // unreliable streams where individual compressed atoms can get lost, re-ordered, or duplicated.
    kStateless,
    // In streaming mode, data compressed by a compressor must be decompressed by another in the
    // exact same sequence. This mode is useful for reliable ordered streams, where the compressor
    // might be able to take advantage of any state previously transmitted.
    kStreaming,
  };

  struct Parameters {
    // The compression level is a number from 0 to 22 (inclusive). Higher compression levels will
    // use more CPU and memory, but may result in better compression. The compression level doesn't
    // seem to affect decompression speed
    int CompressionLevel = kDefaultCompressionLevel;
    // When using multiple ZstdCompression objects that are guaranteed to never be run in parallel,
    // using a shared output buffer will reduce memory usage.
    Optional<ByteSpan> Buffer = std::nullopt;
    // The maximum window size for compression/decompression. This is ignored for stateless
    // compression. Note that ZSTD does not take the window size in bytes, so the actual window size
    // will be the greatest window size that ZSTD allows under the given limit. Additionally, there
    // is minimum window size of ~36KB that is applied to the given limit.
    // The MaxDecompressorWindowSizeBytes should be greater or equal to the the
    // MaxCompressorWindowSizeBytes on the peer.
    std::uint32_t MaxCompressorWindowSizeBytes = 64 * 1024 * 1024;
    std::uint32_t MaxDecompressorWindowSizeBytes = 64 * 1024 * 1024;
  };

  // The recommended size for the shared output buffer.
  static std::size_t RecommendedOutputBufferSize();

  static constexpr int kDefaultCompressionLevel = 4;

  // An untrained compressor.
  explicit ZstdCompression(Mode mode, const Parameters& parameters);
  // A dictionary-based compressor. Loads the given dictionary by reference; the dictionary passed
  // in must remain valid until the last call to compress or decompress.
  explicit ZstdCompression(Mode mode, const Parameters& parameters,
                           const ZstdDictionary& dictionary);

  ZstdCompression(ZstdCompression&&);
  ZstdCompression& operator=(ZstdCompression&&);
  ~ZstdCompression();

  enum class EndDirective {
    kContinue,  // Continue compressing data, but don't flush the output buffer. Encoder decides.
    kFlush,     // Flush the output buffer, but don't end the frame.
    kEnd,       // End the frame, and flush the output buffer.
  };

  // Compress some data, this will append into `compressed`.
  void Compress(ByteSpanConst data, std::vector<std::uint8_t>& compressed,
                EndDirective directive = EndDirective::kFlush);

  // Decompress some data that was previously compressed by zstd (e.g. by using the Compress()
  // method). This can fail (returning an error result) if the input data is not valid compressed
  // data, if the input data was compressed with a dictionary that wasn't given in the constructor,
  // or if the decompressed data size would exceed the maximum message size limit.
  //
  // This will clear `decompressed` before decompressing.
  bool Decompress(ByteSpanConst data, std::vector<std::uint8_t>& decompressed,
                  std::size_t max_message_size);

private:
  struct ZstdCompressionImpl;
  Mode mode;
  std::unique_ptr<ZstdCompressionImpl> impl;
};

}  // namespace somnia
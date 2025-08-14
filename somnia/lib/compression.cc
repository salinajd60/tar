#include "somnia/lib/compression.h"

// Required to unlock "advanced" features of the zstd API, such as custom memory management.
#define ZSTD_STATIC_LINKING_ONLY
#define ZDICT_STATIC_LINKING_ONLY
#include "lib/zdict.h"
#include <zstd.h>

namespace somnia {

namespace {

// The way to set the window size in ZSTD is to set the "window log". This is described by ZSTD as
// the "maximum allowed back-reference distance, expressed as power of 2". However, this doesn't
// seem to actually scale in powers of 2. We iterate through the possible values and take the
// maximum value that gives an estimated size less than or equal to the given window size.
int GetWindowLog(std::uint32_t window_size_bytes) {
  auto* cctx_params = ZSTD_createCCtxParams();
  int result = ZSTD_WINDOWLOG_LIMIT_DEFAULT;
  for (int i = ZSTD_WINDOWLOG_MIN; i <= ZSTD_WINDOWLOG_LIMIT_DEFAULT + 1; ++i) {
    ZSTD_CCtxParams_setParameter(cctx_params, ZSTD_c_windowLog, i);
    if (ZSTD_estimateCStreamSize_usingCCtxParams(cctx_params) > window_size_bytes) {
      result = std::max(ZSTD_WINDOWLOG_MIN, i - 1);
      break;
    }
  }
  ZSTD_freeCCtxParams(cctx_params);
  return result;
}

}  // anonymous namespace

Optional<ZstdDictionaryId> GetZstdFrameDictionaryId(ByteSpanConst frame) {
  ZSTD_frameHeader header{};
  auto result = ZSTD_getFrameHeader(&header, frame.data(), frame.size());
  if (!ZSTD_isError(result)) {
    return {header.dictID};
  }
  spdlog::warn(std::string{"couldn't read frame header from compressed data, "} +
               ZSTD_getErrorName(result));
  return std::nullopt;
}

struct ZstdDictionary::ZstdDictionaryImpl {
  ZstdDictionaryImpl(ZstdDictionaryId id, std::int32_t compression_level,
                     std::vector<std::uint8_t>&& dictionary)
  : Id{id}
  , CompressionLevel{compression_level}
  , Dictionary{std::move(dictionary)}
  , CDict{nullptr, &ZSTD_freeCDict}
  , DDict{nullptr, &ZSTD_freeDDict} {
    auto compression_parameters =
        ZSTD_getCParams(CompressionLevel, /* source size (0 = unknown) */ 0, Dictionary.size());
    // Create the ZSTD compression/decompression dictionaries by reference to avoid duplicating the
    // dictionary.
    auto* ddict = ZSTD_createDDict_advanced(Dictionary.data(), Dictionary.size(), ZSTD_dlm_byRef,
                                            ZSTD_dct_auto, ZSTD_defaultCMem);
    auto* cdict =
        ZSTD_createCDict_advanced(Dictionary.data(), Dictionary.size(), ZSTD_dlm_byRef,
                                  ZSTD_dct_auto, compression_parameters, ZSTD_defaultCMem);
    DDict = std::unique_ptr<ZSTD_DDict, std::size_t (*)(ZSTD_DDict*)>{ddict, &ZSTD_freeDDict};
    CDict = std::unique_ptr<ZSTD_CDict, std::size_t (*)(ZSTD_CDict*)>{cdict, &ZSTD_freeCDict};
  }

  ZstdDictionaryId Id;
  std::int32_t CompressionLevel;
  std::vector<std::uint8_t> Dictionary;
  std::unique_ptr<ZSTD_CDict, std::size_t (*)(ZSTD_CDict*)> CDict;
  std::unique_ptr<ZSTD_DDict, std::size_t (*)(ZSTD_DDict*)> DDict;
};

constexpr ZstdDictionaryId ZstdDictionary::kUntrainedId;

Optional<ZstdDictionary>
ZstdDictionary::Train(const ZstdDictionary::TrainingParameters& training_parameters,
                      ByteSpanConst flat_sample_buffer, std::span<const std::size_t> sizes) {
  if (training_parameters.Id == kUntrainedId) {
    spdlog::warn("dictionary ID " + std::to_string(kUntrainedId) +
                 " is reserved for untrained compression");
    return std::nullopt;
  }

  if (training_parameters.CompressionLevel > ZSTD_maxCLevel() ||
      training_parameters.CompressionLevel < ZSTD_minCLevel()) {
    spdlog::warn("the compression level must be between " + std::to_string(ZSTD_minCLevel()) +
                 " and " + std::to_string(ZSTD_maxCLevel()) + " inclusive");
    return std::nullopt;
  }

  std::vector<std::uint8_t> dictionary;
  dictionary.resize(training_parameters.DictionarySize);

  ZDICT_fastCover_params_t fc_parameters;
  // The fast cover parameters are fairly nested, so memset all the parameters to 0 rather than
  // explicitly initializing the struct with 0 values.
  // This should be safe as ZDICT_trainFromBuffer does this under the hood.
  std::memset(&fc_parameters, 0, sizeof(fc_parameters));
  // These parameters are the default training parameters taken from ZDICT_trainFromBuffer.
  fc_parameters.d = 8;
  fc_parameters.steps = 4;
  fc_parameters.zParams.compressionLevel = training_parameters.CompressionLevel;
  fc_parameters.zParams.dictID = training_parameters.Id;

  std::size_t training_result = ZDICT_optimizeTrainFromBuffer_fastCover(
      dictionary.data(), dictionary.size(), flat_sample_buffer.data(), sizes.data(),
      static_cast<std::uint32_t>(sizes.size()), &fc_parameters);

  if (ZDICT_isError(training_result)) {
    spdlog::warn(std::string{"error training dictionary, "} + ZSTD_getErrorName(training_result));
    return std::nullopt;
  }

  dictionary.erase(dictionary.end() - (dictionary.size() - training_result), dictionary.end());

  ZstdDictionary result;
  result.impl = std::make_unique<ZstdDictionaryImpl>(
      fc_parameters.zParams.dictID, fc_parameters.zParams.compressionLevel, std::move(dictionary));
  return {std::move(result)};
}

Optional<ZstdDictionary> ZstdDictionary::Load(int compression_level, ByteSpanConst data) {
  std::vector<std::uint8_t> dictionary_bytes;
  dictionary_bytes.insert(dictionary_bytes.end(), data.begin(), data.end());

  auto id = ZSTD_getDictID_fromDict(dictionary_bytes.data(), dictionary_bytes.size());
  if (id == kUntrainedId) {
    spdlog::warn("invalid dictionary data");
    return std::nullopt;
  }

  ZstdDictionary dictionary;
  dictionary.impl =
      std::make_unique<ZstdDictionaryImpl>(id, compression_level, std::move(dictionary_bytes));
  return {std::move(dictionary)};
}

ZstdDictionary::ZstdDictionary(ZstdDictionary&&) = default;
ZstdDictionary& ZstdDictionary::operator=(ZstdDictionary&&) = default;

bool ZstdDictionary::operator==(const ZstdDictionary& other) {
  return other.impl->Id == impl->Id && other.impl->CompressionLevel == impl->CompressionLevel &&
      other.impl->Dictionary == impl->Dictionary;
}

ZstdDictionary::~ZstdDictionary() = default;

ZstdDictionaryId ZstdDictionary::Id() const {
  return impl->Id;
}

int ZstdDictionary::CompressionLevel() const {
  return impl->CompressionLevel;
}

ByteSpanConst ZstdDictionary::Data() const {
  return impl->Dictionary;
}

ZstdDictionary::ZstdDictionary() = default;

struct ZstdCompression::ZstdCompressionImpl {
  ZstdCompressionImpl(const Parameters& parameters)
  : cctx{ZSTD_createCCtx_advanced(ZSTD_defaultCMem), &ZSTD_freeCCtx}
  , dctx{ZSTD_createDCtx_advanced(ZSTD_defaultCMem), &ZSTD_freeDCtx}
  // Create a buffer if a shared one hasn't been given.
  , output_vector(parameters.Buffer ? 0 : RecommendedOutputBufferSize())
  , output_buffer{parameters.Buffer ? *parameters.Buffer : output_vector} {
    ZSTD_CCtx_setParameter(cctx.get(), ZSTD_c_compressionLevel, parameters.CompressionLevel);

    auto cctx_window_log = GetWindowLog(parameters.MaxCompressorWindowSizeBytes);
    ZSTD_CCtx_setParameter(cctx.get(), ZSTD_c_windowLog, cctx_window_log);

    auto dctx_window_log = GetWindowLog(parameters.MaxDecompressorWindowSizeBytes);
    ZSTD_DCtx_setParameter(dctx.get(), ZSTD_d_windowLogMax, dctx_window_log);
  }

  ZstdCompressionImpl(const ZstdDictionary* dictionary, const Parameters& parameters)
  : ZstdCompressionImpl(parameters) {
    this->dictionary = dictionary;
    ZSTD_CCtx_refCDict(cctx.get(), this->dictionary->impl->CDict.get());
    ZSTD_DCtx_refDDict(dctx.get(), this->dictionary->impl->DDict.get());
  }

  ZstdCompressionImpl(const ZstdCompressionImpl&) = delete;
  ZstdCompressionImpl& operator=(const ZstdCompressionImpl&) = delete;

  std::unique_ptr<ZSTD_CCtx, std::size_t (*)(ZSTD_CCtx*)> cctx;
  std::unique_ptr<ZSTD_DCtx, std::size_t (*)(ZSTD_DCtx*)> dctx;
  const ZstdDictionary* dictionary = nullptr;
  std::vector<std::uint8_t> output_vector;
  ByteSpan output_buffer;
};

std::size_t ZstdCompression::RecommendedOutputBufferSize() {
  return std::max(ZSTD_CStreamOutSize(), ZSTD_DStreamOutSize());
}

constexpr int ZstdCompression::kDefaultCompressionLevel;

ZstdCompression::ZstdCompression(Mode mode, const Parameters& parameters)
: mode{mode}, impl(std::make_unique<ZstdCompressionImpl>(parameters)) {}

ZstdCompression::ZstdCompression(Mode mode, const Parameters& parameters,
                                 const ZstdDictionary& dictionary)
: mode{mode}, impl(std::make_unique<ZstdCompressionImpl>(&dictionary, parameters)) {}

ZstdCompression::ZstdCompression(ZstdCompression&&) = default;
ZstdCompression& ZstdCompression::operator=(ZstdCompression&&) = default;
ZstdCompression::~ZstdCompression() = default;

void ZstdCompression::Compress(ByteSpanConst data, std::vector<std::uint8_t>& compressed,
                               EndDirective directive) {
  // Default to flushing the output buffer.
  ZSTD_EndDirective end_directive = ZSTD_e_flush;
  switch (directive) {
  case EndDirective::kContinue:
    // Continue compressing data, but don't force flush the output buffer. Encoder decides.
    end_directive = ZSTD_e_continue;
    break;
  case EndDirective::kEnd:
    // End the frame, and flush the output buffer.
    // This will make sure that the frame footer is written.
    end_directive = ZSTD_e_end;
    break;
  case EndDirective::kFlush:
  default:
    break;
  }

  if (mode == Mode::kStateless) {
    ZSTD_CCtx_reset(impl->cctx.get(), ZSTD_reset_session_only);
    // We always end in stateless mode.
    end_directive = ZSTD_e_end;
  }

  ZSTD_inBuffer in_buffer{data.data(), data.size(), 0};
  std::size_t remaining;

  do {
    ZSTD_outBuffer zstd_output_buffer{impl->output_buffer.data(), impl->output_buffer.size(),
                                      /* position */ 0};
    remaining =
        ZSTD_compressStream2(impl->cctx.get(), &zstd_output_buffer, &in_buffer, end_directive);
    assert(!ZSTD_isError(remaining));
    compressed.insert(compressed.end(), impl->output_buffer.begin(),
                      impl->output_buffer.begin() + zstd_output_buffer.pos);
  } while (remaining != 0);
}

bool ZstdCompression::Decompress(ByteSpanConst data, std::vector<std::uint8_t>& decompressed,
                                 std::size_t max_message_size) {
  decompressed.clear();
  std::size_t remaining = 0;

  if (mode == Mode::kStateless) {
    ZSTD_DCtx_reset(impl->dctx.get(), ZSTD_reset_session_only);
  }

  ZSTD_inBuffer in_buffer{data.data(), data.size(), 0};
  bool maybe_more_data = false;

  while (in_buffer.pos < in_buffer.size || maybe_more_data) {
    ZSTD_outBuffer zstd_output_buffer{impl->output_buffer.data(), impl->output_buffer.size(),
                                      /* position */ 0};
    remaining = ZSTD_decompressStream(impl->dctx.get(), &zstd_output_buffer, &in_buffer);
    if (ZSTD_isError(remaining)) {
      spdlog::warn(ZSTD_getErrorName(remaining));
      decompressed.clear();
      return false;
    }

    if (decompressed.size() + zstd_output_buffer.pos > max_message_size) {
      spdlog::warn("decompressed message size would exceed the limit of " +
                   std::to_string(max_message_size) + "B");
      decompressed.clear();
      return false;
    }
    decompressed.insert(decompressed.end(), impl->output_buffer.begin(),
                        impl->output_buffer.begin() + zstd_output_buffer.pos);
    maybe_more_data = zstd_output_buffer.pos == zstd_output_buffer.size;
  }

  if (mode == Mode::kStateless) {
    if (remaining) {
      spdlog::warn("invalid zstd data");
      decompressed.clear();
      return false;
    }
  }

  return true;
}

}  // namespace somnia
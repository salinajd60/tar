#pragma once

#include "somnia/lib/common.h"

namespace somnia {

enum class RLPValueType { STRING, LIST };

struct RLPValueView {
  Optional<ByteSpanConst> string;
  std::vector<RLPValueView> list;

  static RLPValueView FromString(ByteSpanConst string) {
    RLPValueView value;
    value.string = string;
    return value;
  }

  template <typename T>
    requires(traits::IsIntegral<T>)
  static RLPValueView FromStaticNumber(T value, std::vector<std::uint8_t>& storage) {
    storage.clear();

    // Store into bytes.
    std::array<std::uint8_t, sizeof(T)> bytes;
    memcpy(&bytes, &value, sizeof(T));

    bool is_padding = true;

    // `bytes` is little-endian, whereas RLP encodes in big-endian
    // So we reverse the order in the loop below, skipping the padding as it would be wasted space
    for (std::int64_t i = bytes.size() - 1; i >= 0; --i) {
      if (!is_padding) {
        storage.emplace_back(bytes[i]);
      } else if (bytes[i] != 0) {
        is_padding = false;
        storage.emplace_back(bytes[i]);
      }
    }

    return RLPValueView::FromString(storage);
  }

  template <typename T>
  static RLPValueView FromStaticType(const T& value, std::vector<std::uint8_t>& storage) {
    storage.clear();
    storage.resize(sizeof(T));
    memcpy(storage.data(), &value, sizeof(T));
    return RLPValueView::FromString(storage);
  }

  static RLPValueView NilString() {
    return FromString({});
  }

  bool IsNilString() const {
    return string && string->empty();
  }

  template <typename T>
  bool ReadStaticNumber(T& value) const {
    if (!string.has_value() || string->size() > sizeof(T)) {
      return false;
    }

    // Number has leading zeroes, which is 'non-canonical' and so we must reject this.
    if (!string->empty() && (*string)[0] == 0x00) {
      return false;
    }

    // Reset value to zero.
    value = T(0);

    // Numbers are big endian in RLP. Swap to little endian.
    std::array<std::uint8_t, sizeof(T)> bytes;
    std::reverse_copy(string->begin(), string->end(), bytes.begin());
    memcpy(&value, bytes.data(), string->size());
    return true;
  }

  template <typename T>
  bool ReadStaticType(T& value) const {
    static_assert(std::is_trivially_copyable_v<T>);

    if (!string.has_value() || string->size() != sizeof(T)) {
      return false;
    }

    // Copy in string data.
    memcpy(&value, string->data(), sizeof(T));
    return true;
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    if (string) {
      return fmt::format_to(output, "String(\"{}\")", BytesToHex(*string));
    } else {
      output = fmt::format_to(output, "List[");
      auto list_size = list.size();
      for (int i = 0; i < list_size; i++) {
        output = list[i].FormatTo(output);
        if (i != list_size - 1) {
          output = fmt::format_to(output, ", ");
        }
      }
      output = fmt::format_to(output, "]");
      return output;
    }
  }
};

struct RLPEncoder {
  static void Encode(const RLPValueView& value, std::vector<std::uint8_t>& output) {
    output.clear();
    EncodeRecursive(value, output);
  }

  static void EncodeIntoOutput(const RLPValueView& value, std::vector<std::uint8_t>& output) {
    EncodeRecursive(value, output);
  }

private:
  static void EncodeRecursive(const RLPValueView& value, std::vector<std::uint8_t>& output) {
    if (value.string) {
      if (value.string->size() == 1 && (*value.string)[0] < 0x80) {
        output.emplace_back((*value.string)[0]);
      } else {
        EncodeLength(value.string->size(), 0x80, output);
        output.insert(output.end(), value.string->begin(), value.string->end());
      }
    } else {
      std::vector<std::uint8_t> children_output;
      for (const RLPValueView& child : value.list) {
        EncodeRecursive(child, children_output);
      }

      EncodeLength(children_output.size(), 0xC0, output);
      output.insert(output.end(), children_output.begin(), children_output.end());
    }
  }

  static void EncodeLength(std::uint64_t length, std::uint8_t offset,
                           std::vector<std::uint8_t>& output) {
    if (length < 56) {
      output.emplace_back(offset + length);
      return;
    }

    std::uint64_t length_storage = 0;
    ByteSpanConst binary_length = ToBinary(length, length_storage);
    output.emplace_back(binary_length.size() + offset + 55);
    output.insert(output.end(), binary_length.begin(), binary_length.end());
  }

  static ByteSpanConst ToBinary(std::uint64_t value, std::uint64_t& storage) {
    // Find the number of bytes.
    std::size_t num_bytes = 0;
    while (value >= (1ull << (8 * num_bytes))) {
      num_bytes++;
    }

    // Convert to big endian.
    storage = SwapEndian(value);

    // Return the set bits.
    return ByteSpanConst(reinterpret_cast<const std::uint8_t*>(&storage) + 8 - num_bytes,
                         num_bytes);
  }
};

struct RLPDecoder {
  NO_DISCARD static bool Decode(ByteSpanConst input, RLPValueView& output) {
    output.string.reset();
    output.list.clear();

    std::size_t bytes_consumed;
    auto result = DecodeRecursively(input, output, bytes_consumed);
    return result && bytes_consumed == input.size();
  }

private:
  // Returns whether decoding succeeded.
  static Result<void> DecodeRecursively(ByteSpanConst input, RLPValueView& output,
                                        std::size_t& bytes_consumed) {
    output.string.reset();
    output.list.clear();

    if (input.size() == 0) {
      bytes_consumed = 0;
      return ResultError();
    }
    DEBUG_ASSERT(input.size() > 0);

    std::size_t data_offset, data_length;
    RLPValueType type;

    TRY(DecodeLength(input, data_offset, data_length, type));

    if (type == RLPValueType::STRING) {
      ByteSpanConst string_data_span;
      TRY(SafeCreateByteSpan(input, data_offset, data_length, string_data_span));

      output.string.emplace(string_data_span);

      bytes_consumed = data_offset + data_length;
      return ResultOk();
    } else {
      RELEASE_ASSERT(type == RLPValueType::LIST);
      std::size_t bytes_used_so_far = 0;
      while (bytes_used_so_far < data_length) {
        RLPValueView child;
        child.string.reset();
        std::size_t bytes_consumed_by_call;
        ByteSpanConst child_data_span;
        TRY(SafeCreateByteSpan(input, data_offset + bytes_used_so_far,
                               data_length - bytes_used_so_far, child_data_span));

        TRY(DecodeRecursively(child_data_span, child, bytes_consumed_by_call));

        if (bytes_consumed_by_call == 0) {
          // This is the end of the list.
          break;
        } else {
          // This added a valid child.
          output.list.emplace_back(child);
        }

        bytes_used_so_far += bytes_consumed_by_call;
      }

      RELEASE_ASSERT(bytes_used_so_far == data_length);

      bytes_consumed = data_offset + bytes_used_so_far;

      return ResultOk();
    }
  }

  static Result<void> DecodeLength(ByteSpanConst input, std::size_t& data_offset,
                                   std::size_t& data_length, RLPValueType& type) {
    if (input.size() == 0) {
      return ResultError();
    }
    std::uint8_t prefix = input[0];

    // Single-byte string: [0x00, 0x7F]
    if (prefix <= 0x7F) {
      data_offset = 0;
      data_length = 1;
      type = RLPValueType::STRING;
      return ResultOk();
    }

    // Short string: [0x80, 0xB7]
    if (prefix <= 0xB7) {
      data_length = prefix - 0x80;

      // Check buffer boundaries
      if (input.size() < 1 + data_length) {
        return ResultError();
      }

      // Canonical encoding check: Single-byte values must use [0x00, 0x7F] range
      if (data_length == 1 && static_cast<uint8_t>(input[1]) <= 0x7F) {
        return ResultError();
      }

      data_offset = 1;
      type = RLPValueType::STRING;

      return ResultOk();
    }

    // Long string: [0xB8, 0xBF]
    if (prefix <= 0xBF) {
      std::size_t length_of_string_length = prefix - 0xB7;
      if (length_of_string_length == 0 || input.size() < 1 + length_of_string_length) {
        return ResultError();
      }

      ByteSpanConst span;
      TRY(SafeCreateByteSpan(input, 1, length_of_string_length, span));

      // Canonical check for leading zeros
      if (length_of_string_length > 1 && input[1] == 0x00) {
        return ResultError();
      }

      std::size_t string_length;
      TRY(ToInteger(span, string_length));

      // Canonical check for unecessary size
      if (string_length < 56) {
        return ResultError();
      }

      if (AdditionWillOverflow(1ull, length_of_string_length, string_length)) {
        // The string length is too large to process the check below without overflowing.
        return ResultError();
      }

      if (input.size() < 1 + length_of_string_length + string_length) {
        return ResultError();
      }
      data_offset = 1 + length_of_string_length;
      data_length = string_length;
      type = RLPValueType::STRING;

      return ResultOk();
    }

    // Short list: [0xC0, 0xF7]
    if (prefix <= 0xF7) {
      std::size_t list_length = prefix - 0xC0;
      if (input.size() < 1 + list_length) {
        return ResultError();
      }
      data_offset = 1;
      data_length = list_length;
      type = RLPValueType::LIST;

      return ResultOk();
    }

    // Long list: [0xF8, 0xFF]
    if (prefix <= 0xFF) {
      std::size_t length_of_list_length = prefix - 0xF7;
      if (length_of_list_length == 0 || input.size() < 1 + length_of_list_length) {
        return ResultError();
      }

      ByteSpanConst span;
      TRY(SafeCreateByteSpan(input, 1, length_of_list_length, span));

      std::size_t list_length;
      TRY(ToInteger(span, list_length));

      if (AdditionWillOverflow(1ull, length_of_list_length, list_length)) {
        // The encoded list length is too large to process the check below without overflowing.
        return ResultError();
      }

      if (input.size() < 1 + length_of_list_length + list_length) {
        return ResultError();
      }

      // Canonical checks:
      // 1. Length must be >= 56 (otherwise should use short list)
      // 2. No leading zeros in length encoding
      if (list_length < 56 || (length_of_list_length > 1 && input[1] == 0x00)) {
        return ResultError();
      }

      data_offset = 1 + length_of_list_length;
      data_length = list_length;
      type = RLPValueType::LIST;
      return ResultOk();
    }

    return ResultError();
  }

  static Result<void> ToInteger(ByteSpanConst input, std::uint64_t& as_integer) {
    if (input.empty()) {
      return ResultError();
    }
    std::size_t num_bytes = input.size();
    if (num_bytes > 8) {
      num_bytes = 8;
    }

    as_integer = 0;
    for (std::size_t i = 0; i < num_bytes; ++i) {
      as_integer = (as_integer << 8) | static_cast<std::uint8_t>(input[i]);
    }
    return ResultOk();
  }

  static inline Result<void> SafeCreateByteSpan(ByteSpanConst input, std::size_t offset,
                                                std::size_t length, ByteSpanConst& span) {
    if (offset > input.size() || length > input.size() - offset) {
      return ResultError();
    }
    span = ByteSpanConst(input.data() + offset, length);
    return ResultOk();
  }
};

}  // namespace somnia
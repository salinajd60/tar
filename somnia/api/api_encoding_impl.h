#pragma once

#include "somnia/api/api_encoding.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/state/transaction.h"

namespace somnia::api {

inline Result<BlockLabel> BlockLabel::FromString(std::string_view label_string) {
  // Then determine the value based on this string.
  BlockLabel value;
  if (label_string == "latest") {
    value.label_type = LabelType::LATEST;
  } else if (label_string.starts_with("0x")) {
    // This is a block number. Decode as a Quantity.
    value.label_type = LabelType::BLOCK_NUMBER;
    value.block_number = json::Quantity<std::uint64_t>::FromQuantityHex(label_string);
  } else if (label_string == "earliest") {
    value.label_type = LabelType::EARLIEST;
  } else if (label_string == "pending") {
    value.label_type = LabelType::PENDING;
  } else if (label_string == "safe") {
    value.label_type = LabelType::SAFE;
  } else if (label_string == "finalized") {
    value.label_type = LabelType::FINALISED;
  } else {
    // This is an invalid value.
    return ResultError();
  }
  return value;
}

inline std::string BlockLabel::ToString() const {
  switch (label_type) {
  case LabelType::BLOCK_NUMBER:
    return std::string{json::Quantity{*block_number}.ToQuantityHexView()};
  case LabelType::EARLIEST:
    return "earliest";
  case LabelType::LATEST:
    return "latest";
  case LabelType::PENDING:
    return "pending";
  case LabelType::SAFE:
    return "safe";
  case LabelType::FINALISED:
    return "finalized";
  default:
    return "unknown";
  }
}

inline Result<BlockLabelOrHash> BlockLabelOrHash::FromString(std::string_view label_string) {
  BlockLabelOrHash value;
  if (label_string.size() >= 64) {
    // This string is long enough to be a hex hash with potentially 0x prepended. Try and parse as
    // a hash.
    value.block_hash = TRY(json::FixedData<Hash>::FromEncodedData(label_string));
  } else {
    // Otherwise parse as a block label.
    value.block_label = TRY(BlockLabel::FromString(label_string));
  }
  return value;
}

inline std::string BlockLabelOrHash::ToString() const {
  if (block_hash) {
    return BytesToHex(*block_hash);
  } else if (block_label) {
    return block_label->ToString();
  } else {
    return "unknown";
  }
}

}  // namespace somnia::api

namespace glz::detail {

template <>
struct from<JSON, somnia::api::BlockLabel> {
  template <auto Opts>
  static void op(somnia::api::BlockLabel& value, auto&& ctx, auto&&... args) {
    value = {};

    // Read the value as a string.
    std::string_view label_string;
    read<JSON>::op<Opts>(raw_string_t(label_string), ctx, args...);

    // And try and parse that.
    somnia::Result<somnia::api::BlockLabel> result =
        somnia::api::BlockLabel::FromString(label_string);
    if (result) {
      value = *result;
    } else {
      ctx.error = error_code::parse_number_failure;
    }
  }
};

template <>
struct to<JSON, somnia::api::BlockLabel> {
  template <auto Opts>
  static void op(somnia::api::BlockLabel& value, auto&&... args) {
    // Serialise the value.
    std::string label_string = value.ToString();

    // And encode that.
    write<JSON>::op<Opts>(raw_string_t(label_string), args...);
  }
};

template <>
struct from<JSON, somnia::api::BlockLabelOrHash> {
  template <auto Opts>
  static void op(somnia::api::BlockLabelOrHash& value, auto&& ctx, auto&& it, auto&& end) {
    value = {};

    // Skip the whitespace.
    if (skip_ws<Opts>(ctx, it, end)) {
      return;
    }
    if (static_cast<bool>(ctx.error)) {
      return;
    }

    // Look at the first character to determine if this is an object.
    if (*it == '{') {
      // This is an object. Try and parse it as an object containing `blockHash`.
      struct JSONBlockHash {
        somnia::Hash blockHash;
      };
      JSONBlockHash block_hash;
      read<JSON>::op<Opts>(block_hash, ctx, it, end);
      if (static_cast<bool>(ctx.error)) {
        return;
      }

      // Parsing this succeeded. Set the block hash.
      value = block_hash.blockHash;
    } else {
      // This is not an object. Read the value as a string.
      std::string_view label_string;
      read<JSON>::op<Opts>(raw_string_t(label_string), ctx, it, end);

      // And try and parse that.
      somnia::Result<somnia::api::BlockLabelOrHash> result =
          somnia::api::BlockLabelOrHash::FromString(label_string);
      if (result) {
        value = *result;
      } else {
        ctx.error = error_code::parse_number_failure;
      }
    }
  }
};

template <>
struct to<JSON, somnia::api::BlockLabelOrHash> {
  template <auto Opts>
  static void op(somnia::api::BlockLabelOrHash& value, auto&&... args) {
    // Serialise the value.
    std::string label_string = value.ToString();

    // And encode that.
    write<JSON>::op<Opts>(raw_string_t(label_string), args...);
  }
};

template <>
struct to<JSON, somnia::EthereumBloomFilter> {
  template <auto Opts>
  static void op(const somnia::EthereumBloomFilter& value, auto&&... args) {
    // Write the bloom data as a hex string.
    static thread_local std::string hex;
    somnia::BytesToHex(value.GetBloomFilterData(), hex);
    write<JSON>::op<Opts>(raw_string_t(hex), args...);
  }
};

template <>
struct from<JSON, somnia::EthereumBloomFilter> {
  template <auto Opts>
  static void op(somnia::EthereumBloomFilter& value, auto&&... args) {
    // Read the bloom data as a hex encoded array.
    std::array<std::uint8_t, 256> bloom_data;
    read<JSON>::op<Opts>(bloom_data, args...);

    // And covert that to a data.
    value = somnia::EthereumBloomFilter::FromArray(std::move(bloom_data));
  }
};

}  // namespace glz::detail

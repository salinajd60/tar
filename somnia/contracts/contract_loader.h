#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"

namespace somnia {

namespace traits {

// Require a specialisation to use this trait.
template <typename T, typename = void>
struct SolidityTypeIsDynamic {
  static constexpr bool value = T::not_defined;
};

// Integers are not dynamic.
template <typename T>
struct SolidityTypeIsDynamic<T, std::enable_if_t<traits::IsIntegral<T>>> {
  static constexpr bool value = false;
};

// Addresses are not dynamic.
template <>
struct SolidityTypeIsDynamic<Address> {
  static constexpr bool value = false;
};

// Hashes are not dynamic.
template <>
struct SolidityTypeIsDynamic<Hash> {
  static constexpr bool value = false;
};

// Variable lists are dynamic.
template <typename T>
struct SolidityTypeIsDynamic<std::vector<T>> {
  static constexpr bool value = true;
};

// Strings are dynamic.
template <>
struct SolidityTypeIsDynamic<std::string> {
  static constexpr bool value = true;
};

// A tuple is dynamic if it contains any dynamic type.
template <typename FirstValue, typename... Remaining>
struct SolidityTypeIsDynamic<std::tuple<FirstValue, Remaining...>> {
  static constexpr bool value = SolidityTypeIsDynamic<FirstValue>::value ||
      SolidityTypeIsDynamic<std::tuple<Remaining...>>::value;
};

// The tuple base case.
template <typename FirstValue>
struct SolidityTypeIsDynamic<std::tuple<FirstValue>> {
  static constexpr bool value = SolidityTypeIsDynamic<FirstValue>::value;
};

static_assert(!SolidityTypeIsDynamic<uint256>::value);
static_assert(SolidityTypeIsDynamic<std::vector<uint256>>::value);
static_assert(!SolidityTypeIsDynamic<std::tuple<uint256, uint256>>::value);
static_assert(SolidityTypeIsDynamic<std::tuple<uint256, std::vector<uint256>>>::value);
}  // namespace traits

struct SolidityABIEncoding {
  // Encode a uint256 integer.
  static void EncodeValue(std::vector<std::uint8_t>& output, uint256 value) {
    value = SwapEndian(value);
    output.insert(output.end(), reinterpret_cast<const char*>(&value),
                  reinterpret_cast<const char*>(&value) + 32);
  }

  // Encode an address.
  static void EncodeValue(std::vector<std::uint8_t>& output, const Address& value) {
    output.insert(output.end(), 12, 0);
    output.insert(output.end(), reinterpret_cast<const char*>(&value),
                  reinterpret_cast<const char*>(&value) + 20);
  }

  // Encode a hash.
  static void EncodeValue(std::vector<std::uint8_t>& output, const Hash& value) {
    static_assert(sizeof(value) == 32);
    output.insert(output.end(), value.begin(), value.end());
  }

  // Encode a string.
  static void EncodeValue(std::vector<std::uint8_t>& output, const std::string& value) {
    // Encode the vector length.
    EncodeValue(output, static_cast<uint256>(value.size()));

    // We right pad up to the nearest multiple of 32.
    std::size_t padded_size = 32 * ((value.size() + 31) / 32);

    // Get the number of padded bytes.
    std::size_t num_padded_bytes = padded_size - value.size();

    // Write out the bytes.
    output.insert(output.end(), value.begin(), value.end());

    // Write out the padded zeros.
    output.resize(output.size() + num_padded_bytes);
  }

  // Encode a byte array.
  static void EncodeValue(std::vector<std::uint8_t>& output,
                          const std::vector<std::uint8_t>& value) {
    // Encode the vector length.
    EncodeValue(output, static_cast<uint256>(value.size()));

    // We right pad up to the nearest multiple of 32.
    std::size_t padded_size = 32 * ((value.size() + 31) / 32);

    // Get the number of padded bytes.
    std::size_t num_padded_bytes = padded_size - value.size();

    // Write out the bytes.
    output.insert(output.end(), value.begin(), value.end());

    // Write out the padded zeros.
    output.resize(output.size() + num_padded_bytes);
  }

  // Encode a tuple.
  template <typename... Values>
  static void EncodeValue(std::vector<std::uint8_t>& output, const std::tuple<Values...>& tuple) {
    EncodeTuple(output, [&](auto callback_per_element) {
      // Compile time iterate through the tuple elements using std::apply.
      std::apply([&](const auto&... elements) { ((callback_per_element(elements)), ...); }, tuple);
    });
  }

  // Decode a variable size array.
  template <typename T>
  static void EncodeValue(std::vector<std::uint8_t>& output, const std::vector<T>& value) {
    // Encode the length of the array.
    EncodeValue(output, static_cast<uint256>(value.size()));

    // Encode the elements as an ABI tuple.
    EncodeTuple(output, [&](auto callback_per_element) {
      // Iterate the elements dynamically.
      for (const T& element : value) {
        callback_per_element(element);
      }
    });
  }

  // Encode the solidity function selector.
  static std::uint32_t CalculateFunctionSignature(const std::string& signature) {
    Hash signature_hash = Keccak256::HashData(
        ByteSpanConst(reinterpret_cast<const std::uint8_t*>(signature.data()), signature.size()));
    std::uint32_t result;
    memcpy(&result, &signature_hash, 4);
    return result;
  }

  // Encode a solidity function selector.
  static void EncodeFunctionSignature(std::vector<std::uint8_t>& output,
                                      std::uint32_t encoded_signature) {
    output.insert(output.end(), reinterpret_cast<const char*>(&encoded_signature),
                  reinterpret_cast<const char*>(&encoded_signature) + 4);
  }

  // Parameters are encoded as a tuple.
  template <typename... Args>
  static void EncodeParameters(std::vector<std::uint8_t>& output, Args... args) {
    EncodeTuple(output, [&](auto callback_per_element) {
      // Compile time iterate through the parameters.
      ((callback_per_element(args)), ...);
    });
  }

private:
  template <typename IterateTupleElements>
  static void EncodeTuple(std::vector<std::uint8_t>& output,
                          IterateTupleElements&& iterate_tuple_elements) {
    std::size_t tuple_start_index = output.size();

    // Iterate through the tuple elements, encoding the 'head' of each element. For dynamic
    // elements, we don't actually know the head, as it depends on the total length of every head.
    //
    // We therefore leave dynamic heads as zero, and then re-iterate through to fill them in
    // afterwards.
    std::vector<std::size_t> dynamic_element_head_start_indices;
    iterate_tuple_elements([&](const auto& element) {
      if constexpr (traits::SolidityTypeIsDynamic<
                        std::remove_const_t<std::remove_reference_t<decltype(element)>>>::value) {
        // This is a dynamic type. The 'head' is the byte index into the tuple that the actual
        // encoded value begins from, but we don't know this yet. Fill the output with zeros, that
        // we will fill in later.
        dynamic_element_head_start_indices.emplace_back(output.size());
        output.resize(output.size() + 32);
      } else {
        // This is a static type. Encode it.
        EncodeValue(output, element);
      }
    });

    // We have now encoded all of the heads, but the dynamic values have not been encoded, and their
    // heads are zero. We now encode all of the dynamic types, and fill in their head.
    std::size_t next_dynamic_element_index = 0;
    iterate_tuple_elements([&](const auto& element) {
      if constexpr (traits::SolidityTypeIsDynamic<
                        std::remove_const_t<std::remove_reference_t<decltype(element)>>>::value) {
        // This is a dynamic type. Fill in the head, which is the start byte in this tuple that this
        // element is being encoded with.
        uint256 head_value = output.size() - tuple_start_index;
        DEBUG_ASSERT(next_dynamic_element_index < dynamic_element_head_start_indices.size());
        std::size_t head_byte_index =
            dynamic_element_head_start_indices[next_dynamic_element_index];
        next_dynamic_element_index++;
        DEBUG_ASSERT(head_byte_index + 32 <= output.size());
        head_value = SwapEndian(head_value);
        memcpy(&output[head_byte_index], &head_value, 32);

        // And then encode the actual value into the tuple tail.
        EncodeValue(output, element);
      } else {
        // This is a static type. Nothing to do.
      }
    });
  }
};

struct SolidityABIDecoding {
  // Decode a value.
  //
  // This is an override that just lets you skip setting a cursor in the case where it's zero.
  template <typename Value>
  static bool DecodeValue(ByteSpanConst data, Value& value) {
    std::size_t cursor = 0;
    return DecodeValue(data, cursor, value);
  }

  // Decode a uint256 integer.
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor, uint256& value) {
    if (cursor + 32 > data.size()) {
      return false;
    }

    // Copy the value.
    memcpy(&value, &data[cursor], 32);
    cursor += 32;

    // Swap the endianness.
    value = SwapEndian(value);
    return true;
  }

  // Decode a uint256 integer but ensures it fits within 48-bytes, and can therefore safely be used
  // as an index in the decoded stream without overflows.
  static bool Decode48BitValue(ByteSpanConst data, std::size_t& cursor, std::uint64_t& value) {
    uint256 big_int;
    if (!DecodeValue(data, cursor, big_int)) {
      return false;
    }

    Result<std::uint64_t> result = big_int.To48Bit();
    if (result) {
      value = *result;
      return true;
    } else {
      return false;
    }
  }

  // Decode a int256 integer.
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor, int256& value) {
    uint256 value_unsigned;
    if (!DecodeValue(data, cursor, value_unsigned)) {
      return false;
    }
    value = static_cast<int256>(value_unsigned);
    return true;
  }

  // Decode a boolean.
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor, bool& value) {
    uint256 value_256;
    if (!DecodeValue(data, cursor, value_256)) {
      return false;
    }
    value = value_256 != 0;
    // A boolean must contain 0 or 1.
    return value_256 == 0 || value_256 == 1;
  }

  // Decode a hash.
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor, Hash& value) {
    if (cursor + 32 > data.size()) {
      return false;
    }

    // Copy the value.
    static_assert(sizeof(value) == 32);
    memcpy(&value, &data[cursor], 32);
    cursor += 32;
    return true;
  }

  // Decode an address.
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor, Address& value) {
    if (cursor + 32 > data.size()) {
      return false;
    }

    // Skip the 12 padding bytes
    cursor += 12;

    // Copy the value.
    static_assert(sizeof(value) == 20);
    memcpy(&value, &data[cursor], 20);
    cursor += 20;
    return true;
  }

  // Decode a byte array.
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor,
                          std::vector<std::uint8_t>& value) {
    // Decode the vector length.
    std::uint64_t vector_length;
    if (!Decode48BitValue(data, cursor, vector_length)) {
      return false;
    }

    // Pad up to the nearest multiple of 32.
    std::size_t padded_size = 32 * ((vector_length + 31) / 32);
    if (cursor + padded_size > data.size()) {
      // We do not have enough data.
      return false;
    }

    // Copy the data.
    value.resize(vector_length);
    memcpy(value.data(), &data[cursor], vector_length);

    // And increase the cursor by the padded size.
    cursor += padded_size;
    return true;
  }

  // Decode a string.
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor, std::string& value) {
    // Decode the vector length.
    std::uint64_t vector_length;
    if (!Decode48BitValue(data, cursor, vector_length)) {
      return false;
    }

    // Pad up to the nearest multiple of 32.
    std::size_t padded_size = 32 * ((vector_length + 31) / 32);
    if (cursor + padded_size > data.size()) {
      // We do not have enough data.
      return false;
    }

    // Copy the data.
    value.resize(vector_length);
    memcpy(value.data(), &data[cursor], vector_length);

    // And increase the cursor by the padded size.
    cursor += padded_size;
    return true;
  }

  // Decode a tuple.
  template <typename... Values>
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor, std::tuple<Values...>& tuple) {
    return DecodeTuple(data, cursor, [&](auto callback_per_element) {
      // Compile time iterate through the tuple elements using std::apply.
      std::apply([&](auto&... elements) { ((callback_per_element(elements)), ...); }, tuple);
    });
  }

  // Decode a variable size array.
  template <typename T>
  static bool DecodeValue(ByteSpanConst data, std::size_t& cursor, std::vector<T>& value) {
    value.clear();

    // Decode the length of the array.
    std::uint64_t array_length;
    if (!Decode48BitValue(data, cursor, array_length)) {
      return false;
    }

    // Decode the elements as an ABI tuple.
    return DecodeTuple(data, cursor, [&](auto callback_per_element) {
      // Iterate the elements dynamically.
      for (std::size_t i = 0; i < array_length; i++) {
        // Add an element.
        T& element = value.emplace_back();

        // Try and decode the element.
        if (!callback_per_element(element)) {
          // Decoding failed. Stop.
          break;
        }
      }
    });
  }

  // When Solidity contracts revert, they return with the function selector for `Error(string)`,
  // followed by the ABI encoded string. This tries to decode that message as a string. This returns
  // false if the data does not contain a revertion.
  static bool DecodeSolidityRevert(ByteSpanConst data, std::string& output) {
    if (data.size() < 4) {
      // There is not enough data for the function selector.
      return false;
    }

    // This is the first four bytes of the Keccak256 hash of "Error(string)".
    static constexpr std::array<std::uint8_t, 4> kRevertFunctionSelector = {0x08, 0xc3, 0x79, 0xa0};
    if (!std::equal(kRevertFunctionSelector.begin(), kRevertFunctionSelector.end(), data.begin())) {
      // This data does not start with the revert function selector.
      return false;
    }

    // Then try and read an ABI encoded string as a tuple containing a single string.
    std::tuple<std::string> revert_reason;
    if (!DecodeValue(ByteSpanConst{&data[4], data.size() - 4}, revert_reason)) {
      return false;
    }

    // The revert reason could be decoded as a string, but it may contain binary data, so we escape
    // the binary characters.
    output = EscapeBinaryString(std::get<0>(revert_reason));
    return true;
  }

  static Optional<std::string> DecodeSolidityRevert(ByteSpanConst data) {
    std::string result;
    if (DecodeSolidityRevert(data, result)) {
      return result;
    } else {
      return std::nullopt;
    }
  }

private:
  template <typename IterateTupleElements>
  static bool DecodeTuple(ByteSpanConst data, std::size_t& cursor,
                          IterateTupleElements&& iterate_tuple_elements) {
    // Iterate through the tuple elements, decoding the 'head' of each element, and potentially
    // using that to decode the tail.
    std::size_t tuple_start_index = cursor;
    std::size_t tuple_num_tail_bytes = 0;

    bool decoding_failed = false;
    iterate_tuple_elements([&](auto& element) {
      if (decoding_failed) {
        // We have already failed the decoding.
        return false;
      }

      if constexpr (traits::SolidityTypeIsDynamic<
                        std::remove_reference_t<decltype(element)>>::value) {
        // This is a dynamic type. The 'head' is the byte index into the tuple that the actual
        // encoded value begins from.
        std::uint64_t encoded_offset;
        if (!Decode48BitValue(data, cursor, encoded_offset)) {
          // We could not decode the head.
          decoding_failed = true;
          return false;
        }

        // Read the actual value from the 'tail' of the tuple.
        std::size_t value_cursor = tuple_start_index + encoded_offset;
        if (!DecodeValue(data, value_cursor, element)) {
          // We could not decode the value.
          decoding_failed = true;
          return false;
        }

        // Find how many bytes were read.
        std::size_t num_bytes_read = value_cursor - (tuple_start_index + encoded_offset);

        // And add this to the tally of tail bytes in this tuple.
        tuple_num_tail_bytes += num_bytes_read;
      } else {
        // This is a static type. Decode it directly.
        if (!DecodeValue(data, cursor, element)) {
          decoding_failed = true;
          return false;
        }
      }

      return true;
    });

    if (decoding_failed) {
      return false;
    }

    // Decoding the elements succeeded. Add the number of tail bytes to the cursor.
    cursor += tuple_num_tail_bytes;
    return true;
  }
};

struct Contract {
  Contract(std::vector<std::uint8_t> init_code, std::vector<std::uint8_t> runtime_code,
           UnorderedMap<std::string, std::string> function_signatures)
  : init_code{std::move(init_code)}, runtime_code{std::move(runtime_code)} {
    for (const auto& [function_name, signature] : function_signatures) {
      encoded_function_signatures[function_name] =
          SolidityABIEncoding::CalculateFunctionSignature(signature);
    }
  }

  template <typename... ConstructorArgs>
  std::vector<std::uint8_t> GetDeploymentCode(ConstructorArgs... constructor_args) const {
    // In order to deploy a contract, Ethereum uses the contract init code, immediately followed by
    // the ABI encoded constructor arguments.
    std::vector<std::uint8_t> deployment_code = init_code;
    SolidityABIEncoding::EncodeParameters(deployment_code, constructor_args...);
    return deployment_code;
  }

  const std::vector<std::uint8_t>& GetRuntimeCode() const {
    return runtime_code;
  }

  template <typename... Args>
  static ByteSpanConst EncodeFunctionCallWithSelector(std::vector<std::uint8_t>& output,
                                                      std::uint32_t function_selector,
                                                      Args... args) {
    output.clear();

    // Encode the function selector.
    SolidityABIEncoding::EncodeFunctionSignature(output, function_selector);

    // Encode the parameters.
    SolidityABIEncoding::EncodeParameters(output, args...);
    return output;
  }

  template <typename... Args>
  ByteSpanConst EncodeFunctionCall(std::vector<std::uint8_t>& output,
                                   const std::string& function_name, Args... args) const {
    // Get the function signature.
    RELEASE_ASSERT(encoded_function_signatures.count(function_name));
    std::uint32_t function_signature = encoded_function_signatures.at(function_name);

    // And encode.
    return EncodeFunctionCallWithSelector(output, function_signature, args...);
  }

private:
  std::vector<std::uint8_t> init_code;
  std::vector<std::uint8_t> runtime_code;
  UnorderedMap<std::string, std::uint32_t> encoded_function_signatures;
};

struct ContractLoader {
  static Contract LoadContract(const std::string& contract_name);
};

}  // namespace somnia
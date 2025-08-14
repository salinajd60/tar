#include "somnia/execution/precompile_executor_test.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

TEST_F(PrecompileExecutorTest, ECRecover) {
  // Create a random hash.
  Hash hash = NonRandomHash(0);

  // Create a random private key.
  ecdsa::PrivateKey private_key = ecdsa::GenerateNonRandomPrivateKey(1);
  ecdsa::PublicKey public_key = ecdsa::GetPublicKey(private_key);
  Address signer_address = *ecdsa::AddressFromPublicKey(public_key);

  // Sign the hash.
  ecdsa::Signature signature = ecdsa::CreateSignature(hash, private_key);

  // Break up the signature into parts.
  bool v;
  uint256 r;
  uint256 s;
  ecdsa::BreakSignatureIntoParts(signature, v, r, s);

  // Create a request to ECRecover this data. The integers are passed in big endian.
  std::tuple<Hash, uint256, uint256, uint256> request_data;
  std::get<0>(request_data) = hash;
  std::get<1>(request_data) = SwapEndian<uint256>(v ? 28 : 27);
  std::get<2>(request_data) = SwapEndian(r);
  std::get<3>(request_data) = SwapEndian(s);

  static constexpr Address kPrecompileAddress = AddressFromInt(0x1);
  static constexpr std::size_t kExpectedGas = 150000;

  EvmCallFrameResult result =
      ExecutePrecompile(kPrecompileAddress, StaticTypeToByteSpan(request_data));

  // This should return successfully with the address.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 32);
  ASSERT_EQ(BytesToHex(result.data), StaticTypeToHex(AddressToHash(signer_address)));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, ECRecoverInvalidSignature) {
  // Create a request to ECRecover an invalid point on an eliptive curve. The precompile should
  // return no data successfully.
  std::tuple<Hash, uint256, uint256, uint256> request_data;
  std::get<0>(request_data) = NonRandomHash(1);
  std::get<1>(request_data) = 1;
  std::get<2>(request_data) = 2;
  std::get<3>(request_data) = 3;

  static constexpr Address kPrecompileAddress = AddressFromInt(0x1);
  static constexpr std::size_t kExpectedGas = 150000;
  EvmCallFrameResult result =
      ExecutePrecompile(kPrecompileAddress, StaticTypeToByteSpan(request_data));

  // This should return successfully with no data.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 0);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, EmptyECRecover) {
  // Create an ECRecover request with no data. This gets padded in the implementation.
  static constexpr Address kPrecompileAddress = AddressFromInt(0x1);
  static constexpr std::size_t kExpectedGas = 150000;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, {});

  // This should return successfully with no data.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 0);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, SHA256) {
  std::array<std::uint8_t, 1> data = {0xFF};
  Hash expected_hash =
      HexToArray<Hash>("0xa8100ae6aa1940d0b663bb31cd466142ebbdbd5187131b92d93818987832eb89");
  ASSERT_EQ(Sha256::HashData(data), expected_hash);

  static constexpr Address kPrecompileAddress = AddressFromInt(0x2);
  static constexpr std::size_t kExpectedGas = 3600;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the expected hash.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 32);
  ASSERT_EQ(BytesToHex(result.data), StaticTypeToHex(expected_hash));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, EmptySHA256) {
  ByteSpanConst data = {};
  Hash expected_hash =
      HexToArray<Hash>("0xe3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  ASSERT_EQ(Sha256::HashData(data), expected_hash);

  static constexpr Address kPrecompileAddress = AddressFromInt(0x2);
  static constexpr std::size_t kExpectedGas = 3000;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the expected hash.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 32);
  ASSERT_EQ(BytesToHex(result.data), StaticTypeToHex(expected_hash));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, Identity) {
  std::array<std::uint8_t, 1> data = {0xFF};

  static constexpr Address kPrecompileAddress = AddressFromInt(0x4);
  static constexpr std::size_t kExpectedGas = 15 + 3;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the data itself.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 1);
  ASSERT_EQ(BytesToHex(result.data), BytesToHex(data));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, EmptyIdentity) {
  ByteSpanConst data = {};

  static constexpr Address kPrecompileAddress = AddressFromInt(0x4);
  static constexpr std::size_t kExpectedGas = 15;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the empty data.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), data.size());
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, RIPEMD160) {
  std::array<std::uint8_t, 1> data = {0xFF};
  RIPEMD160::Hash expected_hash_160 =
      HexToArray<RIPEMD160::Hash>("0x2c0c45d3ecab80fe060e5f1d7057cd2f8de5e557");

  // Check the hash is correct.
  ASSERT_EQ(RIPEMD160::HashData(data), expected_hash_160);

  Hash expected_hash = AddressToHash(expected_hash_160);

  static constexpr Address kPrecompileAddress = AddressFromInt(0x3);
  static constexpr std::size_t kExpectedGas = 7200;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the expected hash.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 32);
  ASSERT_EQ(BytesToHex(result.data), StaticTypeToHex(expected_hash));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, EmptyRIPEMD160) {
  ByteSpanConst data = {};
  RIPEMD160::Hash expected_hash_160 =
      HexToArray<RIPEMD160::Hash>("0x9c1185a5c5e9fc54612808977ee8f548b2258d31");

  // Check the hash is correct.
  ASSERT_EQ(RIPEMD160::HashData(data), expected_hash_160);

  Hash expected_hash = AddressToHash(expected_hash_160);

  static constexpr Address kPrecompileAddress = AddressFromInt(0x3);
  static constexpr std::size_t kExpectedGas = 6000;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the expected hash.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 32);
  ASSERT_EQ(BytesToHex(result.data), StaticTypeToHex(expected_hash));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, ModExp_Simple) {
  // Create our test values: 8^9 mod 10 = 8
  static constexpr uint256 kBase = 8, kExp = 9, kMod = 10;
  static constexpr std::uint64_t kBaseLen = 1, kExpLen = 1, kModLen = 1;
  static const ByteSpanConst kInput =
      ModExpInputAsBytes(kBaseLen, kExpLen, kModLen, kBase, kExp, kMod);

  // The expected result must have the same length as the mod.
  static const std::vector<std::uint8_t> kExpectedResult = {0x08};

  static constexpr Address kPrecompileAddress = AddressFromInt(0x5);
  static constexpr std::size_t kExpectedGas = 2000;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, kInput);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);

  // The result size should be the same as the mod length.
  ASSERT_EQ(result.data.size(), kExpectedResult.size());

  ASSERT_EQ(BytesToHex(result.data), BytesToHex(kExpectedResult));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, ModExp_BigNum) {
  // Create our test values: 5^101 mod 69,586 = 30,343
  static constexpr uint256 kBase = 5, kExp = 101, kMod = 69'586;
  static constexpr std::uint64_t kBaseLen = 1, kExpLen = 1, kModLen = 3;
  static const ByteSpanConst kInput =
      ModExpInputAsBytes(kBaseLen, kExpLen, kModLen, kBase, kExp, kMod);

  // The expected result must have the same length as the mod.
  static const std::vector<std::uint8_t> kExpectedResult = HexToBytes("007687");

  static constexpr Address kPrecompileAddress = AddressFromInt(0x5);
  static constexpr std::size_t kExpectedGas = 2000;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, kInput);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);

  // The result size should be the same as the mod length.
  ASSERT_EQ(result.data.size(), kExpectedResult.size());
  ASSERT_EQ(BytesToHex(result.data), BytesToHex(kExpectedResult));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, ModExp_GasFormula) {
  static constexpr uint256 kBase = 1, kExp = 100, kMod = 2;
  static constexpr std::uint64_t kBaseLen = 1, kExpLen = 1, kModLen = 100;
  static const ByteSpanConst kInput =
      ModExpInputAsBytes(kBaseLen, kExpLen, kModLen, kBase, kExp, kMod);

  // The expected result must have the same length as the mod.
  static const std::vector<std::uint8_t> kExpectedResult = []() {
    std::vector<std::uint8_t> result(kModLen - 1, 0);
    result.push_back(1);
    return result;
  }();

  static constexpr Address kPrecompileAddress = AddressFromInt(0x5);

  // Expected gas is obtained from the ModExp precompile calculator on
  // https://www.evm.codes/precompiled
  static constexpr std::size_t kExpectedGas = 3380;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, kInput);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);

  // The result size should be the same as the mod length.
  ASSERT_EQ(result.data.size(), kExpectedResult.size());
  ASSERT_EQ(BytesToHex(result.data), BytesToHex(kExpectedResult));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, ModExp_ZeroExp) {
  static constexpr uint256 kBase = 128, kExp = 0, kMod = 128;
  static constexpr std::uint64_t kBaseLen = 300, kExpLen = 0, kModLen = 1;
  static const ByteSpanConst kInput =
      ModExpInputAsBytes(kBaseLen, kExpLen, kModLen, kBase, kExp, kMod);

  // The expected result must have the same length as the mod.
  static const std::vector<std::uint8_t> kExpectedResult = []() {
    std::vector<std::uint8_t> result(kModLen - 1, 0);
    result.push_back(1);
    return result;
  }();

  static constexpr Address kPrecompileAddress = AddressFromInt(0x5);

  // Expected gas is obtained from the ModExp precompile calculator on
  // https://www.evm.codes/precompiled
  // NOTE: The calculator in this case returns a gas of 200 but according to EIP-2565 the gas
  // should be 481. So we think the calculator is wrong.
  static constexpr std::size_t kExpectedGas = 4810;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, kInput);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);

  // The result size should be the same as the mod length.
  ASSERT_EQ(result.data.size(), kExpectedResult.size());
  ASSERT_EQ(BytesToHex(result.data), BytesToHex(kExpectedResult));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, ModExp_Complex) {
  // 13^10,000 mod 126 = 85
  static constexpr uint256 kBase = 13, kExp = 10'000, kMod = 126;
  static constexpr std::uint64_t kBaseLen = 1, kExpLen = 8, kModLen = 10'000;
  static const ByteSpanConst kInput =
      ModExpInputAsBytes(kBaseLen, kExpLen, kModLen, kBase, kExp, kMod);

  // The expected result must have the same length as the mod.
  static const std::vector<std::uint8_t> kExpectedResult = []() {
    std::vector<std::uint8_t> result(kModLen - 1, 0);
    result.push_back(85);
    return result;
  }();

  static constexpr Address kPrecompileAddress = AddressFromInt(0x5);

  // Expected gas is obtained from the ModExp precompile calculator on
  // https://www.evm.codes/precompiled
  static constexpr std::size_t kExpectedGas = 67'708'330;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, kInput);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);

  // The result size should be the same as the mod length.
  ASSERT_EQ(result.data.size(), kExpectedResult.size());
  ASSERT_EQ(BytesToHex(result.data), BytesToHex(kExpectedResult));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, ModExp_ModZero) {
  static constexpr uint256 kBase = 1, kExp = 1, kMod = 0;
  static constexpr std::uint64_t kBaseLen = 1, kExpLen = 1, kModLen = 8;
  static const ByteSpanConst kInput =
      ModExpInputAsBytes(kBaseLen, kExpLen, kModLen, kBase, kExp, kMod);

  static const std::vector<std::uint8_t> kExpectedResult(kModLen, 0);

  static constexpr Address kPrecompileAddress = AddressFromInt(0x5);
  static constexpr std::size_t kExpectedGas = 2000;
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, kInput);

  // This is a mod by zero, however the precompile should still return successfully.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(BytesToHex(result.data), BytesToHex(kExpectedResult));
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, ModExp_ShortInput) {
  static const std::vector<std::uint8_t> kInput = {0x01, 0x02, 0x03};

  static constexpr Address kPrecompileAddress = AddressFromInt(0x5);
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, kInput);

  // This is an invalid input that will revert.
  ASSERT_EQ(result.status, EvmExecutionStatus::OUT_OF_GAS);
}

TEST_F(PrecompileExecutorTest, ModExp_EmptyInput) {
  static const std::vector<std::uint8_t> kInput = {};

  static constexpr Address kPrecompileAddress = AddressFromInt(0x5);
  static constexpr std::size_t kExpectedGas = 2000;
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, kInput);

  // This is an invalid input, however the precompile should still return successfully.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(result.data.size(), 0);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, EcAdd) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x6);

  std::array<uint256, 4> input = {1, 2, 1, 2};
  for (uint256& value : input) {
    value = SwapEndian(value);
  }

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, StaticTypeToByteSpan(input));

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(BytesToHex(result.data),
            "0x030644e72e131a029b85045b68181585d97816a916871ca8d3c208c16d87cfd315ed738c0e0a7c92e784"
            "5f96b2ae9c0a68a6a449e3538fc7ff3ebf7a5a18a2c4");
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 7500);
}

TEST_F(PrecompileExecutorTest, EcAddInvalid) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x6);

  std::vector<std::uint8_t> data;
  data.resize(128, 1);
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  ASSERT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED);
}

TEST_F(PrecompileExecutorTest, EcAddLargeBuffer) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x6);

  std::vector<std::uint8_t> data;
  data.resize(1000);
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(BytesToHex(result.data),
            "0x000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000");
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 7500);
}

TEST_F(PrecompileExecutorTest, EcAddShortBuffer) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x6);

  std::vector<std::uint8_t> data;
  data.resize(10);
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(BytesToHex(result.data),
            "0x000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000");
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 7500);
}

TEST_F(PrecompileExecutorTest, EcMul) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x7);

  std::array<uint256, 3> input = {1, 2, 2};
  for (uint256& value : input) {
    value = SwapEndian(value);
  }

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, StaticTypeToByteSpan(input));

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(BytesToHex(result.data),
            "0x030644e72e131a029b85045b68181585d97816a916871ca8d3c208c16d87cfd315ed738c0e0a7c92e784"
            "5f96b2ae9c0a68a6a449e3538fc7ff3ebf7a5a18a2c4");
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 60000);
}

TEST_F(PrecompileExecutorTest, EcMulLargeBuffer) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x7);

  std::vector<std::uint8_t> data;
  data.resize(1000);
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(BytesToHex(result.data),
            "0x000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000");
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 60000);
}

TEST_F(PrecompileExecutorTest, EcMulSmallBuffer) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x7);

  std::vector<std::uint8_t> data;
  data.resize(10);
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(BytesToHex(result.data),
            "0x000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000");
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 60000);
}

TEST_F(PrecompileExecutorTest, EcPairing) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x8);

  std::array<uint256, 12> input = {
      uint256::FromHexString("0x2cf44499d5d27bb186308b7af7af02ac5bc9eeb6a3d147c186b21fb1b76e18da"),
      uint256::FromHexString("0x2c0f001f52110ccfe69108924926e45f0b0c868df0e7bde1fe16d3242dc715f6"),
      uint256::FromHexString("0x1fb19bb476f6b9e44e2a32234da8212f61cd63919354bc06aef31e3cfaff3ebc"),
      uint256::FromHexString("0x22606845ff186793914e03e21df544c34ffe2f2f3504de8a79d9159eca2d98d9"),
      uint256::FromHexString("0x2bd368e28381e8eccb5fa81fc26cf3f048eea9abfdd85d7ed3ab3698d63e4f90"),
      uint256::FromHexString("0x2fe02e47887507adf0ff1743cbac6ba291e66f59be6bd763950bb16041a0a85e"),
      uint256::FromHexString("0x0000000000000000000000000000000000000000000000000000000000000001"),
      uint256::FromHexString("0x30644e72e131a029b85045b68181585d97816a916871ca8d3c208c16d87cfd45"),
      uint256::FromHexString("0x1971ff0471b09fa93caaf13cbf443c1aede09cc4328f5a62aad45f40ec133eb4"),
      uint256::FromHexString("0x091058a3141822985733cbdddfed0fd8d6c104e9e9eff40bf5abfef9ab163bc7"),
      uint256::FromHexString("0x2a23af9a5ce2ba2796c1f4e453a370eb0af8c212d9dc9acd8fc02c2e907baea2"),
      uint256::FromHexString("0x23a8eb0b0996252cb548a4487da97b02422ebc0e834613f954de6c7e0afdc1fc"),
  };
  for (uint256& value : input) {
    value = SwapEndian(value);
  }

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, StaticTypeToByteSpan(input));

  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(BytesToHex(result.data),
            "0x0000000000000000000000000000000000000000000000000000000000000001");
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), 28250000);
}

TEST_F(PrecompileExecutorTest, EcPairingWrongBufferSize) {
  static constexpr Address kPrecompileAddress = AddressFromInt(0x8);

  std::vector<std::uint8_t> data;
  data.resize(1000);
  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  ASSERT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED);
}

TEST_F(PrecompileExecutorTest, PointEvaluation) {
  auto input = HexToBytes(
      "01e798154708fe7789429634053cbf9f99b619f9f084048927333fce637f549b564c0a11a0f704f4fc3e8acfe0f8"
      "245f0ad1347b378fbf96e206da11a5d3630624d25032e67a7e6a4910df5834b8fe70e6bcfeeac0352434196bdf4b"
      "2485d5a18f59a8d2a1a625a17f3fea0fe5eb8c896db3764f3185481bc22f91b4aaffcca25f26936857bc3a7c2539"
      "ea8ec3a952b7873033e038326e87ed3e1276fd140253fa08e9fc25fb2d9a98527fc22a2c9612fbeafdad446cbc7b"
      "cdbdcd780af2c16a");

  static constexpr Address kPrecompileAddress = AddressFromInt(0x0a);
  static constexpr std::size_t kExpectedGas = 2500000;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, input);

  // This should return successfully with the expected constant.
  ASSERT_EQ(result.status, EvmExecutionStatus::SUCCESS);
  ASSERT_EQ(
      BytesToHex(result.data),
      "0x000000000000000000000000000000000000000000000000000000000000100073eda753299d7d483339d8"
      "0809a1d80553bda402fffe5bfeffffffff00000001");
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, PointEvaluationBadProof) {
  auto input = HexToBytes(
      "01e798154708fe7789429634053cbf9f99b619f9f084048927333fce637f549b564c0a11a0f704f4fc3e8acfe0f8"
      "245f0ad1347b378fbf96e206da11a5d3630624d25032e67a7e6a4910df5834b8fe70e6bcfeeac0352434196bdf4b"
      "2485d5a18f59a8d2a1a625a17f3fea0fe5eb8c896db3764f3185481bc22f91b4aaffcca25f26936857bc3a7c2539"
      "ea8ec3a952b7873033e038326e87ed3e1276fd140253fa08e9fc25fb2d9a98527fc22a2c9612fbeafdad446cbc7b"
      "DEADdeadDEADdead");

  static constexpr Address kPrecompileAddress = AddressFromInt(0x0a);
  static constexpr std::size_t kExpectedGas = 2500000;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, input);

  // This should revert
  ASSERT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, PointEvaluationBadCommitment) {
  auto input = HexToBytes(
      "FFe798154708fe7789429634053cbf9f99b619f9f084048927333fce637f549b564c0a11a0f704f4fc3e8acfe0f8"
      "245f0ad1347b378fbf96e206da11a5d3630624d25032e67a7e6a4910df5834b8fe70e6bcfeeac0352434196bdf4b"
      "2485d5a18f59a8d2a1a625a17f3fea0fe5eb8c896db3764f3185481bc22f91b4aaffcca25f26936857bc3a7c2539"
      "ea8ec3a952b7873033e038326e87ed3e1276fd140253fa08e9fc25fb2d9a98527fc22a2c9612fbeafdad446cbc7b"
      "cdbdcd780af2c16a");

  static constexpr Address kPrecompileAddress = AddressFromInt(0x0a);
  static constexpr std::size_t kExpectedGas = 2500000;

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, input);

  // This should revert
  ASSERT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, Blake2EmptyMessage) {
  static ByteSpanConst data;
  static constexpr Address kPrecompileAddress = AddressFromInt(0x9);
  static constexpr std::size_t kExpectedGas{0};

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the expected hash.
  ASSERT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, Blake2MessageTooSmall) {
  static const std::vector<std::uint8_t> data = HexToBytes(
      "00000c48c9bdf267e6096a3ba7ca8485ae67bb2bf894fe72f36e3cf1361d5f3af54fa5d182e6ad7f520e511f6c3e"
      "2b8c68059b6bbd41fbabd9831f79217e1319cde05b61626300000000000000000000000000000000000000000000"
      "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
      "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
      "00000000000000000000000300000000000000000000000000000001");
  static constexpr Address kPrecompileAddress = AddressFromInt(0x9);
  static constexpr std::size_t kExpectedGas{0};

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the expected hash.
  ASSERT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, Blake2MessageTooLarge) {
  static const std::vector<std::uint8_t> data = HexToBytes(
      "000000000c48c9bdf267e6096a3ba7ca8485ae67bb2bf894fe72f36e3cf1361d5f3af54fa5d182e6ad7f520e511f"
      "6c3e2b8c68059b6bbd41fbabd9831f79217e1319cde05b6162630000000000000000000000000000000000000000"
      "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
      "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
      "000000000000000000000000000300000000000000000000000000000001");
  static constexpr Address kPrecompileAddress = AddressFromInt(0x9);
  static constexpr std::size_t kExpectedGas{0};

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the expected hash.
  ASSERT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}

TEST_F(PrecompileExecutorTest, Blake2InvalidFinalFlag) {
  static const std::vector<std::uint8_t> data = HexToBytes(
      "0000000c48c9bdf267e6096a3ba7ca8485ae67bb2bf894fe72f36e3cf1361d5f3af54fa5d182e6ad7f520e511f6c"
      "3e2b8c68059b6bbd41fbabd9831f79217e1319cde05b616263000000000000000000000000000000000000000000"
      "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
      "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
      "0000000000000000000000000300000000000000000000000000000002");
  static constexpr Address kPrecompileAddress = AddressFromInt(0x9);
  static constexpr std::size_t kExpectedGas{0};

  EvmCallFrameResult result = ExecutePrecompile(kPrecompileAddress, data);

  // This should return successfully with the expected hash.
  ASSERT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED);
  ASSERT_EQ(resource_manager.GetTotalGasConsumed(), kExpectedGas);
}
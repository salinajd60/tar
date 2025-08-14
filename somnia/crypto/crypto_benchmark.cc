// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "somnia/crypto/crypto.h"
#include <benchmark/benchmark.h>
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>

using namespace somnia;

static void ECDSACreateBenchmark(benchmark::State& state) {
  ecdsa::PrivateKey private_key = ecdsa::GenerateNonRandomPrivateKey(0);
  Hash message_hash = NonRandomHash(0);
  for (auto _ : state) {
    ecdsa::Signature signature = ecdsa::CreateSignature(message_hash, private_key);
    benchmark::DoNotOptimize(signature);
  }
}
BENCHMARK(ECDSACreateBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void ECDSAVerifyBenchmark(benchmark::State& state) {
  ecdsa::PrivateKey private_key = ecdsa::GenerateNonRandomPrivateKey(0);
  ecdsa::PublicKey public_key = ecdsa::GetPublicKey(private_key);
  Hash message_hash = NonRandomHash(0);
  ecdsa::Signature signature = ecdsa::CreateSignature(message_hash, private_key);

  for (auto _ : state) {
    bool result = ecdsa::VerifySignature(public_key, message_hash, signature);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(ECDSAVerifyBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void ECDSARecoverAddressBenchmark(benchmark::State& state) {
  ecdsa::PrivateKey private_key = ecdsa::GenerateNonRandomPrivateKey(0);
  Hash message_hash = NonRandomHash(0);
  ecdsa::Signature signature = ecdsa::CreateSignature(message_hash, private_key);

  for (auto _ : state) {
    auto result = ecdsa::RecoverAddressFromSignature(message_hash, signature);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(ECDSARecoverAddressBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void BLSNonPopCreateBenchmark(benchmark::State& state) {
  bls::PrivateKey private_key = bls::GenerateNonRandomPrivateKey(0);
  Hash message_hash = NonRandomHash(0);
  for (auto _ : state) {
    bls::non_pop::Signature signature = bls::non_pop::CreateSignature(message_hash, private_key);
    benchmark::DoNotOptimize(signature);
  }
}
BENCHMARK(BLSNonPopCreateBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void BLSNonPopVerifyBenchmark(benchmark::State& state) {
  bls::PrivateKey private_key = bls::GenerateNonRandomPrivateKey(0);
  bls::PublicKey public_key = bls::GetPublicKey(private_key);
  Hash message_hash = NonRandomHash(0);
  bls::non_pop::Signature signature = bls::non_pop::CreateSignature(message_hash, private_key);

  for (auto _ : state) {
    bool result = bls::non_pop::VerifySignature(public_key, message_hash, signature);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(BLSNonPopVerifyBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void BLSPopCreateBenchmark(benchmark::State& state) {
  bls::PrivateKey private_key = bls::GenerateNonRandomPrivateKey(0);
  Hash message_hash = NonRandomHash(0);
  for (auto _ : state) {
    bls::pop::Signature signature = bls::pop::CreateSignature(message_hash, private_key);
    benchmark::DoNotOptimize(signature);
  }
}
BENCHMARK(BLSPopCreateBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void BLSPopVerifyBenchmark(benchmark::State& state) {
  bls::PrivateKey private_key = bls::GenerateNonRandomPrivateKey(0);
  bls::PublicKey public_key = bls::GetPublicKey(private_key);
  Hash message_hash = NonRandomHash(0);
  bls::pop::Signature signature = bls::pop::CreateSignature(message_hash, private_key);

  for (auto _ : state) {
    bool result = bls::pop::VerifySignature(public_key, message_hash, signature);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(BLSPopVerifyBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void BLSPopAggregateBenchmark(benchmark::State& state) {
  std::vector<bls::PrivateKey> private_keys;
  std::vector<bls::PublicKey> public_keys;
  for (std::size_t i = 0; i < 1000; i++) {
    bls::PrivateKey private_key = bls::GenerateRandomPrivateKey();
    bls::PublicKey public_key = bls::GetPublicKey(private_key);
    private_keys.emplace_back(private_key);
    public_keys.emplace_back(public_key);
  }

  Hash message_hash = NonRandomHash(0);

  // Sign the message with each private key.
  std::vector<bls::pop::Signature> signatures;
  for (const auto& private_key : private_keys) {
    auto signature = bls::pop::CreateSignature(message_hash, private_key);
    signatures.emplace_back(signature);
  }

  for (auto _ : state) {
    auto aggregated_signature = bls::pop::CreateAggregateSignatureOnSameMessage(signatures);
    benchmark::DoNotOptimize(aggregated_signature);
  }
}
BENCHMARK(BLSPopAggregateBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void BLSPopAggregateVerifyBenchmark(benchmark::State& state) {
  std::vector<bls::PrivateKey> private_keys;
  std::vector<bls::pop::ProofOfPossessedPublicKey> public_keys;
  for (std::size_t i = 0; i < 1000; i++) {
    bls::PrivateKey private_key = bls::GenerateRandomPrivateKey();
    bls::PublicKey public_key = bls::GetPublicKey(private_key);
    private_keys.emplace_back(private_key);
    public_keys.emplace_back(
        bls::pop::ProofOfPossessedPublicKey::UnsafeUnvalidatedPublicKey(public_key));
  }

  Hash message_hash = NonRandomHash(0);

  // Sign the message with each private key.
  std::vector<bls::pop::Signature> signatures;
  for (const auto& private_key : private_keys) {
    auto signature = bls::pop::CreateSignature(message_hash, private_key);
    signatures.emplace_back(signature);
  }

  // Then aggregate these signatures.
  auto aggregated_signature = bls::pop::CreateAggregateSignatureOnSameMessage(signatures);

  for (auto _ : state) {
    bool result = bls::pop::VerifyAggregateSignatureOnSameMessage(aggregated_signature,
                                                                  message_hash, public_keys);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(BLSPopAggregateVerifyBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

static void AccountLinkVerifyBenchmark(benchmark::State& state) {
  crypto::PrivateKeys private_keys = crypto::PrivateKeys::GenerateNonRandomKeys(1);
  crypto::PublicKeys public_keys = private_keys.GetPublicKeys();
  AccountBLSLink account_bls_link = public_keys.GetAccountBLSLink();
  for (auto _ : state) {
    auto result = account_bls_link.Verify(public_keys.GetAddress());
    RELEASE_ASSERT(result);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(AccountLinkVerifyBenchmark)->Unit(benchmark::TimeUnit::kMicrosecond);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}
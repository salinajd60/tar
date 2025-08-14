#pragma once

#include "somnia/crypto/bls.h"
#include "somnia/crypto/ecdsa.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/smash/smash.h"

namespace somnia {

// An account can choose to link itself to a BLS public key. If it does this, that public key can
// then sign transactions on behalf of this account.
struct AccountBLSLink {
  bls::PublicKey bls_public_key;
  bls::pop::ProofOfPossession proof_of_possession;
  bls::ProofOfAddress proof_of_address;

  Optional<bls::pop::ProofOfPossessedPublicKey> Verify(const Address& account) const {
    if (!bls::VerifyProofOfAddress(bls_public_key, account, proof_of_address)) {
      return std::nullopt;
    }

    Optional<bls::pop::ProofOfPossessedPublicKey> proved_public_key =
        bls::pop::VerifyProofOfPossession(bls_public_key, proof_of_possession);
    if (!proved_public_key) {
      return std::nullopt;
    }

    return proved_public_key;
  }

  auto CollectProperties() const {
    return smash::Properties(bls_public_key, proof_of_possession, proof_of_address);
  }
};

namespace crypto {
struct PublicKeys {
  PublicKeys() : address{ZeroAddress()}, ecdsa_public_key({}) {}

  static Optional<PublicKeys> PublicKeysFromECDSAPublicKey(const ecdsa::PublicKey& public_key) {
    Optional<Address> address = ecdsa::AddressFromPublicKey(public_key);
    if (!address) {
      return std::nullopt;
    }

    PublicKeys public_keys;
    public_keys.ecdsa_public_key = public_key;
    public_keys.address = *address;
    return public_keys;
  }

  const Address& GetAddress() const {
    return address;
  }

  const ecdsa::PublicKey& GetECDSAPublicKey() const {
    return ecdsa_public_key;
  }

  bool HasBLSPublicKey() const {
    return bls_public_key.has_value();
  }

  const bls::PublicKey& GetBLSPublicKey() const {
    RELEASE_ASSERT(bls_public_key);
    return *bls_public_key;
  }

  const AccountBLSLink& GetAccountBLSLink() const {
    RELEASE_ASSERT(account_bls_link);
    return *account_bls_link;
  }

  bls::pop::ProofOfPossessedPublicKey ProveBLSPublicKey() const {
    RELEASE_ASSERT(account_bls_link);
    Optional<bls::pop::ProofOfPossessedPublicKey> proved_public_key =
        bls::pop::VerifyProofOfPossession(*bls_public_key, account_bls_link->proof_of_possession);
    RELEASE_ASSERT(proved_public_key);
    return *proved_public_key;
  }

  // You must provide a valid BLS proof of possession in order to add a BLS public key, as well
  // as a valid proof of address, linking the ECDSA account to this BLS one.
  bool TryAddBLSPublicKey(const bls::PublicKey& public_key,
                          const bls::pop::ProofOfPossession& proof_of_possession,
                          const bls::ProofOfAddress& proof_of_address) {
    if (bls_public_key) {
      return false;
    }

    if (!bls::VerifyProofOfAddress(public_key, address, proof_of_address)) {
      return false;
    }

    Optional<const bls::pop::ProofOfPossessedPublicKey&> proved_public_key =
        bls::pop::VerifyProofOfPossession(public_key, proof_of_possession);
    if (!proved_public_key) {
      return false;
    }

    bls_public_key.emplace(public_key);

    account_bls_link.emplace();
    account_bls_link->bls_public_key = *bls_public_key;
    account_bls_link->proof_of_possession = proof_of_possession;
    account_bls_link->proof_of_address = proof_of_address;
    return true;
  }

  bool operator==(const PublicKeys& other) const {
    return address == other.address && ecdsa_public_key == other.ecdsa_public_key &&
        bls_public_key == other.bls_public_key;
  }

  auto CollectProperties() const {
    return smash::Properties(address, ecdsa_public_key, bls_public_key, account_bls_link);
  }

private:
  Address address;
  ecdsa::PublicKey ecdsa_public_key;
  Optional<bls::PublicKey> bls_public_key;
  Optional<AccountBLSLink> account_bls_link;
};

struct PrivateKeys {
  static PrivateKeys CreateFromKeys(bls::PrivateKey bls_private_key,
                                    ecdsa::PrivateKey ecdsa_private_key) {
    PrivateKeys keys;
    keys.ecdsa_private_key = ecdsa_private_key;
    keys.bls_private_key = bls_private_key;
    keys.address = *ecdsa::AddressFromPublicKey(ecdsa::GetPublicKey(ecdsa_private_key));

    keys.public_keys =
        *PublicKeys::PublicKeysFromECDSAPublicKey(ecdsa::GetPublicKey(ecdsa_private_key));
    bls::PublicKey bls_public_key = bls::GetPublicKey(bls_private_key);
    bool result = keys.public_keys.TryAddBLSPublicKey(
        bls_public_key, bls::pop::CreateProofOfPossession(bls_private_key),
        bls::CreateProofOfAddress(bls_public_key, ecdsa_private_key));
    RELEASE_ASSERT(result);
    return keys;
  }

  static PrivateKeys GenerateRandomKeys() {
    return CreateFromKeys(bls::GenerateRandomPrivateKey(), ecdsa::GenerateRandomPrivateKey());
  }

  static PrivateKeys GenerateNonRandomKeys(std::uint64_t seed) {
    return CreateFromKeys(bls::GenerateNonRandomPrivateKey(seed),
                          ecdsa::GenerateNonRandomPrivateKey(seed));
  }

  const ecdsa::PrivateKey& GetECDSAPrivateKey() const {
    return ecdsa_private_key;
  }

  const bls::PrivateKey& GetBLSPrivateKey() const {
    return bls_private_key;
  }

  const Address& GetAddress() const {
    return address;
  }

  const PublicKeys& GetPublicKeys() const {
    return public_keys;
  }

  bls::ProofOfAddress CreateProofOfAddress() const {
    bls::PublicKey bls_public_key = bls::GetPublicKey(bls_private_key);
    return bls::CreateProofOfAddress(bls_public_key, ecdsa_private_key);
  }

  bls::pop::Signature CreateProofOfPossession() const {
    return bls::pop::CreateProofOfPossession(bls_private_key);
  }

  auto CollectProperties() const {
    return smash::Properties(ecdsa_private_key, bls_private_key, public_keys, address);
  }

private:
  ecdsa::PrivateKey ecdsa_private_key;
  bls::PrivateKey bls_private_key;
  crypto::PublicKeys public_keys;
  Address address;
};

struct KeyFile {
  static KeyFile CreateFromFile(const std::string& file_path);
  static KeyFile CreateFromKeys(const PrivateKeys& keys);
  PrivateKeys GetPrivateKeys() const;

  std::string ecdsa_key;
  std::string bls_key;
};
}  // namespace crypto
}  // namespace somnia

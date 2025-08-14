#include "somnia/epoch/epoch_committee_override_parameters.h"
#include "somnia/lib/json_encoding.h"

namespace somnia {

crypto::PublicKeys EpochNodePublicKeys::ToPublicKeys() const {
  crypto::PublicKeys node_public_keys =
      *crypto::PublicKeys::PublicKeysFromECDSAPublicKey(ecdsa_public_key);
  RELEASE_ASSERT(node_public_keys.TryAddBLSPublicKey(bls_public_key, bls_proof_of_possession,
                                                     proof_of_address));
  RELEASE_ASSERT(node_public_keys.GetAddress() == address);
  return node_public_keys;
}

EpochNodePublicKeys EpochNodePublicKeys::FromPublicKeys(const crypto::PublicKeys& public_keys) {
  EpochNodePublicKeys node_public_keys;
  node_public_keys.address = public_keys.GetAddress();
  node_public_keys.ecdsa_public_key = public_keys.GetECDSAPublicKey();
  node_public_keys.bls_public_key = public_keys.GetBLSPublicKey();
  auto bls_link = public_keys.GetAccountBLSLink();
  node_public_keys.bls_proof_of_possession = bls_link.proof_of_possession;
  node_public_keys.proof_of_address = bls_link.proof_of_address;
  return node_public_keys;
}

void EpochCommitteeOverrideParameters::LoadOverridesFromFileIfPresent() {
  if (config_file.has_value()) {
    const std::string file_contents = ReadStringFile(*config_file);
    json::DeserialiseJSONChecked(file_contents, overrides);
  }
}

}  // namespace somnia
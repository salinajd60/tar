#pragma once

#include "somnia/crypto/bls.h"
#include "somnia/crypto/crypto.h"
#include "somnia/crypto/ecdsa.h"

namespace somnia {

struct EpochNodePublicKeys {
  Address address;
  ecdsa::PublicKey ecdsa_public_key;
  bls::PublicKey bls_public_key;
  bls::pop::ProofOfPossession bls_proof_of_possession;
  bls::ProofOfAddress proof_of_address;

  crypto::PublicKeys ToPublicKeys() const;
  static EpochNodePublicKeys FromPublicKeys(const crypto::PublicKeys& public_keys);
};

// This struct represents a committee override for a particular epoch. This means that when the
// `EpochManager` is asked for the current node committee (which informs the PBFT network and
// consensus as whole), it usually takes that from the node committee/staking contracts on-chain,
// but if there's an override for that epoch number, then the committee is taken from here instead.
//
// This is a back channel override that is to be used in exceptional circumstances where the chain
// is stalled and requires manual intervention.
//
// Notes:
// - In an overridden committee, the nodes are assigned their votes as if they all had equal stake.
// - An overridden epoch is considered part of the formal rules of the protocol, hence this is a
// protocol parameter, and must be kept there even after the overridden epoch is passed, as it is
// necessary for replay.
struct EpochCommitteeOverride {
  EpochNumber epoch_number;
  std::vector<EpochNodePublicKeys> epoch_committee_nodes;
};

struct EpochCommitteeOverrideParameters {
  HELP(
      "Path to a file that sets the epoch committee overrides. If set, the contents of this file "
      "will overwrite the list of overrides from the preset (set via --parameters-preset). This "
      "deserialises as a std::vector<EpochCommitteeOverride>.")
  Optional<std::string> config_file;

  // A list of epoch committee overrides.
  std::vector<EpochCommitteeOverride> overrides;

  void LoadOverridesFromFileIfPresent();
};

}  // namespace somnia

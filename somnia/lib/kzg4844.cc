#include "kzg4844.h"
#include "sha256.h"
#include "somnia/lib/common.h"
#include <ckzg.h>

namespace somnia {

// The trusted_setup.txt has been embedded in the `c_kzg_4844_trusted_setup_embedded` build target.
SOMNIA_DEFINE_EMBEDDED_BINARY_FILE(c_kzg_4844_trusted_setup_embedded, kTrustedSetupBinaryData)

KZGSettings InitializeKZGSettings() {
  KZGSettings kzg_settings;

  // Open the trusted setup binary data as a read-only FILE*.
  FILE* trusted_setup_file = fmemopen(const_cast<std::uint8_t*>(kTrustedSetupBinaryData.data()),
                                      kTrustedSetupBinaryData.size(), "rb");
  if (trusted_setup_file == nullptr) {
    RELEASE_ASSERT("Failed to open KZG4844 trusted setup in memory file");
  }
  C_KZG_RET ret = load_trusted_setup_file(&kzg_settings, trusted_setup_file, 0);
  fclose(trusted_setup_file);
  if (ret != C_KZG_OK) {
    RELEASE_ASSERT("Failed to load KZG4844 trusted setup file");
  }

  return kzg_settings;
}

KZGSettings* GetSettings() {
  // We initialise the library on the first call to GetSettings, as it is slow to setup and is not
  // required for all tests and commands.
  static KZGSettings settings = InitializeKZGSettings();
  return &settings;
}

static bool kAllowPreLoad = true;

void Kzg4844::EnsureLibraryIsLoaded() {
  if (kAllowPreLoad) {
    // Ensure the settings are initialised.
    GetSettings();
  }
}

void Kzg4844::DisableLibraryPreload() {
  kAllowPreLoad = false;
}

Hash Kzg4844::KzgToVersionedHash(const KzgBytes48& commitment) {
  Hash commitment_hash = Sha256::HashData(commitment);
  // blobCommitmentVersionKZG
  commitment_hash[0] = 0x01;
  return commitment_hash;
}

bool Kzg4844::VerifyKzgProof(const KzgBytes48& commitment, const KzgBytes32& z, const KzgBytes32& y,
                             const KzgBytes48& proof) {
  bool ok;
  C_KZG_RET ret = verify_kzg_proof(&ok, reinterpret_cast<const Bytes48*>(commitment.data()),
                                   reinterpret_cast<const Bytes32*>(z.data()),
                                   reinterpret_cast<const Bytes32*>(y.data()),
                                   reinterpret_cast<const Bytes48*>(proof.data()), GetSettings());
  return ret == C_KZG_OK && ok;
}
}  // namespace somnia
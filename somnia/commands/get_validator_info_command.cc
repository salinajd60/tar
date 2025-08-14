#include "somnia/commands/get_validator_info_command.h"

#include "somnia/lib/json_encoding.h"
#include "somnia/test/test_user.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* GetValidatorInfoCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand(
      "get-validator-info",
      "Prints out the public keys and signatures required to register as a validator.");

  cmd->add_option("--key-file", options.key_file, "The private keys of the validator to print.");
  return cmd;
}

int GetValidatorInfoCommand::Execute(const CLI::App* app) {
  // Load the validator account.
  crypto::PublicKeys validator_account =
      crypto::KeyFile::CreateFromFile(options.key_file).GetPrivateKeys().GetPublicKeys();

  // And print the required public keys and signatures.
  spdlog::info("Address:             {}", validator_account.GetAddress());
  spdlog::info("ECDSA public key:    {}", validator_account.GetECDSAPublicKey());
  spdlog::info("BLS public key:      {}", validator_account.GetBLSPublicKey());
  spdlog::info("Proof of possession: {}",
               validator_account.GetAccountBLSLink().proof_of_possession);
  spdlog::info("Proof of address:    {}", validator_account.GetAccountBLSLink().proof_of_address);
  spdlog::info("JSON: {}",
               json::SerialiseJSONPretty(EpochNodePublicKeys::FromPublicKeys(validator_account)));
  return 0;
}

}  // namespace commands
}  // namespace somnia

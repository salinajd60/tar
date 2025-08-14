#include "somnia/commands/generate_private_keys_command.h"
#include "somnia/crypto/crypto.h"
#include "somnia/lib/json_encoding.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* GeneratePrivateKeysCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("generate-private-keys", "Generate random private keys");

  cmd->add_option("--output-file", options.output_file, "Where to output the private key file");

  return cmd;
}

int GeneratePrivateKeysCommand::Execute(const CLI::App* app) {
  // Create random private keys.
  crypto::PrivateKeys keys = crypto::PrivateKeys::GenerateRandomKeys();

  // And output the keys.
  crypto::KeyFile key_file = crypto::KeyFile::CreateFromKeys(keys);
  std::string key_file_json;
  json::SerialiseJSON(key_file, key_file_json);
  WriteStringFile(options.output_file, key_file_json);

  spdlog::info("Private keys with address {} output to {}", keys.GetAddress(), options.output_file);
  return 0;
}

}  // namespace commands
}  // namespace somnia

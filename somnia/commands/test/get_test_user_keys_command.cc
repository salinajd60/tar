#include "somnia/commands/test/get_test_user_keys_command.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/test/test_user.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* GetTestUserKeysCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("get-test-user-keys", "Extract keys for a test user");

  cmd->add_option("--test-user-set-path", options.test_user_set_path,
                  "The path to the serialised user set to extract the keys from");
  cmd->add_option("--test-user-index", options.test_user_index,
                  "The test user index whose keys to extract");
  cmd->add_option("--output-keys-file", options.output_keys_file,
                  "Where to output the private key file");
  cmd->add_option("--output-address-file", options.output_address_file,
                  "Where to output the address text file");

  return cmd;
}

int GetTestUserKeysCommand::Execute(const CLI::App* app) {
  // Load the test user set to be used as the genesis accounts.
  TestUserSet test_user_set = TestUserSet::LoadFromFile(options.test_user_set_path);

  // Get the test user to extract.
  TestUser test_user = test_user_set[options.test_user_index];

  spdlog::info("Test user {} has address {} with ECDSA private key {} and BLS private key {}",
               options.test_user_index, test_user.address,
               test_user.private_keys->GetECDSAPrivateKey(),
               test_user.private_keys->GetBLSPrivateKey());

  if (!options.output_keys_file.empty()) {
    // Write out the private keys.
    crypto::KeyFile key_file =
        crypto::KeyFile::CreateFromKeys(test_user.private_keys.value_checked());
    std::string key_file_json;
    json::SerialiseJSON(key_file, key_file_json);
    spdlog::info("Saving private keys to {}", options.output_keys_file);
    WriteStringFile(options.output_keys_file, key_file_json);
  }

  if (!options.output_address_file.empty()) {
    // Write out the address.
    spdlog::info("Saving address to {}", options.output_address_file);
    WriteStringFile(options.output_address_file, BytesToHex(test_user.address));
  }
  return 0;
}

}  // namespace commands
}  // namespace somnia

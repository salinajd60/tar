#include "somnia/commands/test/create_test_user_set_command.h"
#include "somnia/test/test_user.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* CreateTestUserSetCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("create-test-user-set", "Create a test user set");

  cmd->add_option("--num-test-users", options.num_test_users, "The number of test users to create");
  cmd->add_option("--output-path", options.output_path,
                  "Where to output the serialised test user set");

  return cmd;
}

int CreateTestUserSetCommand::Execute(const CLI::App* app) {
  spdlog::info("Creating a test user set with {} accounts.", options.num_test_users);
  TestUserSet user_set =
      TestUserSet::CreateNonRandomUserSet(0, static_cast<std::size_t>(options.num_test_users));
  spdlog::info("Saving to {}", options.output_path);
  WriteBinaryFile(options.output_path, smash::SerialiseToBuffer(user_set));
  return 0;
}

}  // namespace commands
}  // namespace somnia

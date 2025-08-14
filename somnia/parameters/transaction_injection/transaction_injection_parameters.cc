#include "somnia/parameters/transaction_injection/transaction_injection_parameters.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/parameters/transaction_injection/testnet_bottle_fork_injected_transactions.h"

namespace somnia {

void InjectedTransactionsParameters::LoadAdditionalInjectionsFromFileIfPresent() {
  if (additional_injections_file.has_value()) {
    // Load additional transactions from the given file.
    std::vector<TransactionInjection> additional_injections;
    const std::string file_contents = ReadStringFile(*additional_injections_file);

    // This deserialisation must succeed.
    json::DeserialiseJSONChecked(file_contents, additional_injections);

    // And insert these transactions to the already scheduled injections.
    std::move(additional_injections.begin(), additional_injections.end(),
              std::back_inserter(scheduled_injections));
  }
}

const TransactionInjection kTestnetBottleTransactionInjection{
    TransactionInjection::Time{107'720'999, true},
    TransactionInjection::RawTransactions{kBottleTransactions.begin(), kBottleTransactions.end()}};

}  // namespace somnia

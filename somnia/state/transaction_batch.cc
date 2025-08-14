#include "somnia/state/transaction_batch.h"
#include "somnia/crypto/bls.h"
#include "somnia/crypto/crypto.h"
#include "somnia/lib/common_basic.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_merkle_tree.h"
#include <atomic>
#include <functional>

namespace somnia {

bool TransactionBatchView::DecodeAndValidateBatch(const ChainParameters& chain_parameters,
                                                  const LedgerBlockNumber current_block_number,
                                                  const SharedWorldState& world_state,
                                                  Span<TransactionView> transactions) const {
  RELEASE_ASSERT(transactions.size() == NumTransactions());

  if (!chain_parameters.protocol_parameters.allow_transaction_batches) {
    // Transaction batches are not supported, so should always be considered invalid.
    return false;
  }

  if (NumTransactions() >
      chain_parameters.protocol_parameters.max_num_transactions_per_transaction_bundle) {
    // This batch has too many transactions.
    return false;
  }

  // Load the versioned parameters for this block.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(current_block_number);

  // Decode the transactions.
  static thread_local std::vector<TransactionMerkleTree::Transaction> merkle_tree_transactions;
  merkle_tree_transactions.clear();
  static thread_local std::vector<bls::pop::ProofOfPossessedPublicKey> merkle_signature_public_keys;
  merkle_signature_public_keys.clear();
  std::size_t num_non_merkle_transactions = 0;
  std::uint64_t total_validation_gas = 0;
  smash::SmashDecoder transaction_decoder{encoded_transactions};
  for (std::size_t transaction_index = 0; transaction_index < NumTransactions();
       transaction_index++) {
    // Decode the transaction.
    TransactionView& transaction = transactions[transaction_index];
    if (!transaction_decoder.TryRead(transaction)) {
      // Decoding this transaction failed. Stop.
      return false;
    }

    // Verify the transaction itself is valid.
    if (!transaction.TransactionIsValid(chain_parameters, versioned_parameters)) {
      return false;
    }

    // Calculate the transaction signed hash.
    Hash transaction_signed_hash = GetTransactionHashUsedForSigning(transaction);

    // And add this to the merkle tree transactions.
    merkle_tree_transactions.emplace_back(transaction.from, transaction_signed_hash);

    // Verify if this transaction sender has a linked BLS key.
    Optional<bls::pop::ProofOfPossessedPublicKey> linked_public_key =
        world_state.GetAccountBLSLink(chain_parameters, current_block_number, transaction.from);
    if (!linked_public_key) {
      spdlog::warn("Linked BLS account {} does not exist. We received an invalid data chain batch.",
                   AddressToHexString(transaction.from));
      return false;
    }

    if (transaction.transaction_type == TransactionType::ACCOUNT_BLS_LINK) {
      // We don't allow account BLS link transactions in a batch. This is because we require senders
      // to already have linked BLS keys before they can send transactions, and BLS links are
      // immutable.
      return false;
    }

    // Look in non_merkle_signatures to see if this transaction is the next non merkle signature.
    bool has_non_merkle_signature = num_non_merkle_transactions < non_merkle_signatures.size() &&
        non_merkle_signatures[num_non_merkle_transactions].first == transaction_index;

    if (has_non_merkle_signature) {
      // This transaction was not merkle signed. Get the non merkle signature.
      const ecdsa::Signature& non_merkle_signature =
          non_merkle_signatures[num_non_merkle_transactions].second;

      // Add the validation gas used on this non-Merkle signature.
      total_validation_gas += transaction.GetValidationGasFeeIfECDSASigned(chain_parameters);

      // And validate this signature.
      if (ecdsa::RecoverAddressFromSignature(transaction_signed_hash, non_merkle_signature) !=
          Optional{transaction.from}) {
        return false;
      }

      // And bump the number of non merkle signatures.
      num_non_merkle_transactions++;
    } else {
      // This transaction was merkle root signed with a linked BLS key. Verify with the linked key.
      merkle_signature_public_keys.emplace_back(*linked_public_key);
    }
  }

  // Then build a Merkle tree out of the transactions.
  static thread_local TransactionMerkleTree transaction_merkle_tree;
  transaction_merkle_tree.LoadTransactions(merkle_tree_transactions, false);

  // Make sure this matches the given merkle root.
  if (transaction_merkle_tree.GetRoot() != merkle_root) {
    return false;
  }

  if (merkle_aggregate_signature) {
    // Add the validation gas for the merkle signature.
    total_validation_gas += chain_parameters.protocol_parameters.bls_signature_validation_gas;
  }

  // Check that the total validation gas is correct.
  if (total_validation_gas != validation_gas) {
    return false;
  }

  if (!merkle_aggregate_signature) {
    // If no aggregate signature was produced, every transaction must not have been merkle signed.
    if (merkle_signature_public_keys.size() > 0) {
      spdlog::warn("Missing merkle aggregate signature, but some transactions were merkle signed.");
      return false;
    }
  } else {
    if (merkle_signature_public_keys.size() <
        chain_parameters.protocol_parameters.minimum_transactions_for_merkle_signature) {
      // Not enough transactions were merkle signed. The batch should have used an ECDSA signature
      // for each transaction.
      return false;
    }

    // Verify the aggregate signature.
    if (merkle_aggregate_signature &&
        !bls::pop::VerifyAggregateSignatureOnSameMessage(*merkle_aggregate_signature, merkle_root,
                                                         merkle_signature_public_keys)) {
      spdlog::warn("Invalid merkle aggregate signature {} merkle root {} num pub keys {}.",
                   BytesToHex(*merkle_aggregate_signature),
                   HashToHexString(transaction_merkle_tree.GetRoot()),
                   merkle_signature_public_keys.size());
      return false;
    }
  }

  return true;
}

TransactionId
CalculateTransactionBatchTransactionIdFromMerkleRoot(const Hash& merkle_root,
                                                     std::uint64_t transaction_index) {
  // Load the first 30 bytes of the merkle root hash.
  TransactionId transaction_id = merkle_root;

  // Then copy in the lower two bytes of the transaction index at the end.
  RELEASE_ASSERT(transaction_index < (1ull << 16));
  memcpy(&transaction_id[transaction_id.size() - 2], &transaction_index, 2);
  return transaction_id;
}

TransactionId
CalculateTransactionBatchTransactionIdFromTransactionBundleId(const TransactionBundleId& bundle_id,
                                                              std::uint64_t transaction_index) {
  // Load the first 30 bytes of the bundle ID.
  TransactionId transaction_id = bundle_id;

  // Then copy in the lower two bytes of the transaction index at the end.
  RELEASE_ASSERT(transaction_index < (1ull << 16));
  memcpy(&transaction_id[transaction_id.size() - 2], &transaction_index, 2);
  return transaction_id;
}

TransactionBatchBuilder::TransactionBatchBuilder(const ChainParameters& chain_parameters)
: chain_parameters{chain_parameters} {}

void TransactionBatchBuilder::AddTransaction(const TransactionView& transaction,
                                             const ecdsa::Signature& non_merkle_signature) {
  RELEASE_ASSERT(!finalised);

  // Calculate the hash which was signed for this transaction.
  Hash transaction_signed_hash =
      TransactionBatchView::GetTransactionHashUsedForSigning(transaction);

  // Add the transaction. We verify the signature in Finalise.
  TransactionData transaction_data;
  transaction_data.transaction_sender = transaction.from;
  transaction_data.transaction_nonce = transaction.nonce;
  transaction_data.transaction_signed_hash = transaction_signed_hash;
  transaction_data.transaction_validation_gas_cost_if_ecdsa_signed =
      transaction.GetValidationGasFeeIfECDSASigned(chain_parameters);
  transaction_data.encoded_transaction_bundle = smash::SerialiseToVector(transaction);
  transaction_data.non_merkle_signature = non_merkle_signature;
  transactions.emplace_back(transaction_data);
}

std::size_t TransactionBatchBuilder::NumTransactions() const {
  return transactions.size();
}

void TransactionBatchBuilder::Finalise() {
  RELEASE_ASSERT(!finalised);
  finalised = true;

  // Create a merkle tree of the transactions.
  static thread_local std::vector<TransactionMerkleTree::Transaction> merkle_tree_transactions;
  merkle_tree_transactions.clear();
  for (const auto& transaction : transactions) {
    merkle_tree_transactions.emplace_back(transaction.transaction_sender,
                                          transaction.transaction_signed_hash);
  }
  transaction_merkle_tree.emplace();
  transaction_merkle_tree->LoadTransactions(merkle_tree_transactions, true);

  // Wait for a merkle signature from every sender of a transaction.
  for (const auto& transaction : transactions) {
    merkle_signatures_remaining.emplace(transaction.transaction_sender);
  }
}

const TransactionMerkleTree& TransactionBatchBuilder::GetFinalisedMerkleTree() const {
  RELEASE_ASSERT(finalised);
  return *transaction_merkle_tree;
}

std::uint64_t TransactionBatchBuilder::GetNumMerkleSignaturesRemaining() const {
  RELEASE_ASSERT(finalised);
  return merkle_signatures_remaining.size();
}

std::uint64_t TransactionBatchBuilder::GetNumMerkleSignaturesReceived() const {
  RELEASE_ASSERT(finalised);
  return merkle_signatures.size();
}

void TransactionBatchBuilder::SubmitMerkleSignature(const Address& account,
                                                    const bls::pop::Signature& merkle_signature) {
  RELEASE_ASSERT(finalised);
  if (!merkle_signatures_remaining.count(account)) {
    // We are not expecting this account to sign.
    return;
  }

  // Look up the signatures we already have for this account.
  auto& signatures = merkle_signatures[account];

  // See if we already have this signature.
  for (const auto& signature : signatures.merkle_signatures) {
    if (signature == merkle_signature) {
      // We already have the same signature.
      return;
    }
  }

  // This is a new signature. Add it. We validate the signatures in VerifyAllMerkleSignatures.
  signatures.merkle_signatures.emplace_back(merkle_signature);

  // And mark that we have a signature from this account.
  merkle_signatures_remaining.erase(account);
}

TransactionBatchView TransactionBatchBuilder::BuildBatchView(const SharedWorldState& world_state) {
  RELEASE_ASSERT(finalised);

  // Create the transaction batch.
  TransactionBatchView batch;
  batch.num_transactions = transactions.size();
  batch.merkle_root = transaction_merkle_tree->GetRoot();

  // Verify all of the signatures in `merkle_signatures`. Any invalid signatures will be removed.
  if (merkle_signatures.size() > 0) {
    batch.merkle_aggregate_signature = VerifyAllMerkleSignatures(world_state);
  }

  // Count the number of transactions which will use a Merkle signature.
  std::uint64_t num_transactions_using_merkle_signature = 0;
  for (const auto& transaction : transactions) {
    if (merkle_signatures.contains(transaction.transaction_sender)) {
      num_transactions_using_merkle_signature++;
    }
  }

  if (num_transactions_using_merkle_signature <
      chain_parameters.protocol_parameters.minimum_transactions_for_merkle_signature) {
    // Not enough transactions are using the merkle signature, so it is cheaper to just use the
    // ECDSA signatures for each one (and this is enforced during verification).
    merkle_signatures.clear();
    batch.merkle_aggregate_signature.reset();
    num_transactions_using_merkle_signature = 0;
  }

  // Then add each valid transaction to the batch.
  batch.validation_gas = 0;
  if (num_transactions_using_merkle_signature > 0) {
    // Add the validation cost for the merkle signature.
    batch.validation_gas += chain_parameters.protocol_parameters.bls_signature_validation_gas;
  }
  for (std::size_t transaction_index = 0; transaction_index < transactions.size();
       transaction_index++) {
    const auto& transaction = transactions[transaction_index];

    // Add the encoded transaction.
    built_batch_encoded_transactions.insert(built_batch_encoded_transactions.end(),
                                            transaction.encoded_transaction_bundle.begin(),
                                            transaction.encoded_transaction_bundle.end());

    if (!merkle_signatures.count(transaction.transaction_sender)) {
      // We do not have a merkle signature for this sender. Add the non merkle signature for this
      // transaction.
      batch.non_merkle_signatures.emplace_back(transaction_index, transaction.non_merkle_signature);

      // And add the ECDSA verification cost to the total validation gas limit.
      batch.validation_gas += transaction.transaction_validation_gas_cost_if_ecdsa_signed;
    }
  }

  // Store a view onto this builder's encoded transaction memory.
  batch.encoded_transactions = built_batch_encoded_transactions;
  return batch;
}

Optional<bls::pop::AggregateSignature>
TransactionBatchBuilder::VerifyAllMerkleSignatures(const SharedWorldState& world_state) {
  RELEASE_ASSERT(finalised);
  RELEASE_ASSERT(merkle_signatures.size() > 0);

  // We have received a BLS signature of the merkle root from some of the public keys. These have
  // not been validated yet, so some may not be valid.
  //
  // We check if _all_ signatures are valid using a BLS batched verification, and then check each
  // one if they are not all valid.
  //
  // First collect the BLS public keys. The user of this builder has guaranteed that each added
  // transaction's sender already has a linked public key.
  std::vector<Address> invalid_signatures;
  UnorderedMap<HashableAddress, bls::pop::ProofOfPossessedPublicKey> proved_public_keys;
  for (auto& [sender_address, signatures] : merkle_signatures) {
    // We look up the BLS public key, with a maximum possible block number, making all BLS links
    // valid. This is because the caller has guaranteed they have only added transactions from
    // accounts with valid BLS links.
    Optional<bls::pop::ProofOfPossessedPublicKey> linked_bls_public_key =
        world_state.GetAccountBLSLink(chain_parameters,
                                      std::numeric_limits<LedgerBlockNumber>::max(),
                                      sender_address.address);

    // This must succeed, as only valid transactions are added to this builder.
    RELEASE_ASSERT(linked_bls_public_key);

    if (signatures.merkle_signatures.size() > 1) {
      // There are multiple different signatures that have been submitted from this account, and we
      // can only use one. Find the first valid signature, and just use that one.
      Optional<bls::pop::Signature> first_valid_signature;
      for (const auto& signature : signatures.merkle_signatures) {
        if (bls::pop::VerifySignature(linked_bls_public_key->GetPublicKey(),
                                      transaction_merkle_tree->GetRoot(), signature)) {
          // This is a valid signature. Use this one.
          first_valid_signature = signature;
          break;
        }
      }

      if (!first_valid_signature) {
        // None of the signatures were valid for this account.
        invalid_signatures.emplace_back(sender_address.address);
        continue;
      }

      // Replace the signatures with this single valid signature.
      signatures.merkle_signatures.clear();
      signatures.merkle_signatures.emplace_back(*first_valid_signature);
    }

    // Add the proved BLS public key from the database.
    proved_public_keys.emplace(sender_address, *linked_bls_public_key);
  }
  for (const Address& sender_address : invalid_signatures) {
    merkle_signatures.erase(sender_address);
  }

  // Then go through each transaction, and collect the merkle signature and public key for each
  // transaction whose sender has a merkle signature.
  std::vector<bls::pop::Signature> all_bls_merkle_signatures;
  std::vector<bls::pop::ProofOfPossessedPublicKey> all_bls_public_keys;
  for (const auto& transaction : transactions) {
    auto signature_it = merkle_signatures.find(transaction.transaction_sender);
    if (signature_it == merkle_signatures.end()) {
      // This transaction sender did not submit any valid merkle signature.
      continue;
    }

    // Add the signature.
    RELEASE_ASSERT(signature_it->second.merkle_signatures.size() == 1);
    all_bls_merkle_signatures.emplace_back(signature_it->second.merkle_signatures[0]);
    all_bls_public_keys.emplace_back(proved_public_keys.at(transaction.transaction_sender));
  }

  if (merkle_signatures.size() == 0) {
    RELEASE_ASSERT(all_bls_merkle_signatures.size() == 0);
    RELEASE_ASSERT(all_bls_public_keys.size() == 0);
    return std::nullopt;
  }

  // Then create an aggregate signature.
  bls::pop::AggregateSignature aggregate_signature =
      bls::pop::CreateAggregateSignatureOnSameMessage(all_bls_merkle_signatures);

  // And verify it, to see if every received signature was correct.
  if (!bls::pop::VerifyAggregateSignatureOnSameMessage(
          aggregate_signature, transaction_merkle_tree->GetRoot(), all_bls_public_keys)) {
    // At least one of the BLS pop signatures is not valid. Check all of them individually.
    invalid_signatures.clear();
    for (const auto& [address, received_signatures] : merkle_signatures) {
      RELEASE_ASSERT(received_signatures.merkle_signatures.size() == 1);
      const auto& bls_public_key = proved_public_keys.at(address).GetPublicKey();
      if (!bls::pop::VerifySignature(bls_public_key, transaction_merkle_tree->GetRoot(),
                                     received_signatures.merkle_signatures[0])) {
        spdlog::warn("Received invalid merkle signature {} {} {}", bls_public_key,
                     transaction_merkle_tree->GetRoot(), received_signatures.merkle_signatures[0]);
        invalid_signatures.emplace_back(address.address);
      }
    }

    // Remove any invalid signatures.
    for (const auto& public_key : invalid_signatures) {
      merkle_signatures.erase(public_key);
    }

    // Then aggregate the valid signatures again.
    all_bls_merkle_signatures.clear();
    all_bls_public_keys.clear();
    for (const auto& transaction : transactions) {
      auto signature_it = merkle_signatures.find(transaction.transaction_sender);
      if (signature_it != merkle_signatures.end()) {
        Optional<bls::pop::ProofOfPossessedPublicKey> linked_bls_public_key =
            world_state.GetAccountBLSLink(chain_parameters,
                                          std::numeric_limits<LedgerBlockNumber>::max(),
                                          transaction.transaction_sender);
        // This must exist.
        RELEASE_ASSERT(linked_bls_public_key);

        // Add the signature.
        RELEASE_ASSERT(signature_it->second.merkle_signatures.size() == 1);
        all_bls_merkle_signatures.emplace_back(signature_it->second.merkle_signatures[0]);
        all_bls_public_keys.emplace_back(*linked_bls_public_key);
      }
    }

    if (all_bls_merkle_signatures.empty()) {
      // There are now no merkle signatures.
      return std::nullopt;
    }

    return bls::pop::CreateAggregateSignatureOnSameMessage(all_bls_merkle_signatures);
  } else {
    // Every signature was valid. Return the aggregated signature.
    return aggregate_signature;
  }
}

}  // namespace somnia
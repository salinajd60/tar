#include "somnia/state/block.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/rlp.h"
#include "somnia/state/gas_price_oracle.h"

namespace somnia {

ByteSpanConst LedgerBlock::EthereumRLPEncodeBlock(const ChainParameters& chain_parameters) const {
  // Load the versioned parameters for this block.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          consensus_block.block_number);

  // The Ethereum block format is defined in go-ethereum/core/types/block.go.
  static thread_local std::vector<std::vector<std::uint8_t>> storage;
  storage.resize(16);
  static thread_local RLPValueView rlp_block;
  rlp_block.list.resize(16);

  // Write the parent hash into the RLP block.
  rlp_block.list[0] = RLPValueView::FromStaticType(parent_ledger_block_hash, storage[0]);

  // This is the SHA3 hash of the empty uncle set.
  static const Hash kEmptyUncleHash =
      HexToArray<Hash>("0x1dcc4de8dec75d7aab85b567b6ccd41ad312451b948a7413f0a142fd40d49347");
  rlp_block.list[1] = RLPValueView::FromStaticType(kEmptyUncleHash, storage[1]);

  if (versioned_parameters.null_miner_address) {
    // Use the zero address as the block miner.
    rlp_block.list[2] = RLPValueView::FromStaticType(ZeroAddress(), storage[2]);
  } else {
    // Use the consensus block proposer as the block miner.
    rlp_block.list[2] = RLPValueView::FromStaticType(consensus_block.proposer_address, storage[2]);
  }

  // Record the state snapshot.
  rlp_block.list[3] =
      RLPValueView::FromStaticType(execution_block.execution_state_snapshot, storage[3]);

  // For the transaction and receipt hashes, we use a flat BLAKE3 hash over all transaction and
  // receipt data in the block, however certain Ethereum clients require that blocks that contain no
  // transactions, have the specific Keccak256 hash of the empty RLP list. This is `EmptyTxsHash` in
  // geth.
  //
  // We therefore use this hardcoded hash, if there are no transactions in the block. This is a like
  // for like replacement to the empty BLAKE3 hash.
  static const Hash kEmptyTransactionBundleIdsHash =
      smash::HashValue<std::vector<TransactionBundleId>>({});
  if (execution_block.transaction_ids_hash == kEmptyTransactionBundleIdsHash) {
    // This block had no transactions. Use the same empty RLP hash as Ethereum.
    static const Hash kEmptyRlpListHash =
        HexToArray<Hash>("56e81f171bcc55a6ff8345e692c0f86e5b48e01b996cadc001622fb5e363b421");
    rlp_block.list[4] = RLPValueView::FromStaticType(kEmptyRlpListHash, storage[4]);
    rlp_block.list[5] = RLPValueView::FromStaticType(kEmptyRlpListHash, storage[5]);
  } else {
    // Otherwise use the flat BLAKE3 hash format unique to Somnia.
    rlp_block.list[4] =
        RLPValueView::FromStaticType(execution_block.transaction_ids_hash, storage[4]);
    rlp_block.list[5] = RLPValueView::FromStaticType(execution_block.receipts_hash, storage[5]);
  }

  // The logs bloom filter we fill with 256 full bytes, which will always return true when tested
  // for logs. This is of course an inneficient Bloom filter (!), but Ethereum uses a fixed size
  // bloom filter, so if you have orders of magnitudes more transactions per block, this will end up
  // being almost fully set anyway, with the false positive performance degrading.
  //
  // This way, Ethereum conforming client code will still behave correctly when testing the bloom
  // filter, but will of course be innefficient.
  static constexpr std::array<std::uint8_t, 256> kFullBloomFilter = []() {
    std::array<std::uint8_t, 256> filter;
    filter.fill(0xFF);
    return filter;
  }();
  rlp_block.list[6] = RLPValueView::FromStaticType(kFullBloomFilter, storage[6]);

  // The difficulty we set to zero.
  rlp_block.list[7] = RLPValueView::FromStaticNumber(0, storage[7]);

  // Write the consensus information into the RLP block.
  rlp_block.list[8] = RLPValueView::FromStaticNumber(consensus_block.block_number, storage[8]);
  // We use the execution gas as this is analogous to Ethereum gas.
  rlp_block.list[9] =
      RLPValueView::FromStaticNumber(execution_block.execution_gas_limit, storage[9]);
  rlp_block.list[10] =
      RLPValueView::FromStaticNumber(execution_block.execution_gas_used, storage[10]);
  // Ethereum expects the unix epoch timestamp in seconds, not milliseconds.
  // Safety of the block is still guaranteed by the presence of fully accurate timestamps in the
  // consensus and execution blocks that are used in the extra data hash.
  rlp_block.list[11] =
      RLPValueView::FromStaticNumber(consensus_block.timestamp / 1000, storage[11]);

  // We store the combined hashes of the consensus and execution block headers in the extra data, so
  // we include everything in those headers in the block hash.
  Hash extra_data =
      smash::HashCombine(consensus_block.CalculateHash(), execution_block.CalculateHash());
  rlp_block.list[12] = RLPValueView::FromStaticType(extra_data, storage[12]);

  // The mix hash and nonce we set to zero.
  rlp_block.list[13] = RLPValueView::FromStaticType(ZeroHash(), storage[13]);
  rlp_block.list[14] = RLPValueView::FromStaticType<std::array<std::uint8_t, 8>>({}, storage[14]);

  // Then we include the base fee, which is constant for Somnia.
  rlp_block.list[15] = RLPValueView::FromStaticNumber(
      GasPriceOracle::GetGasPrice(execution_block.execution_gas_price, versioned_parameters),
      storage[15]);

  // Then encode the RLP block.
  static thread_local std::vector<std::uint8_t> encoded_block;
  RLPEncoder::Encode(rlp_block, encoded_block);
  return encoded_block;
}

Hash LedgerBlock::CalculateHash(const ChainParameters& chain_parameters) const {
  // The hash is the Keccak256 hash of the RLP encoded Ethereum block format, the same as Ethereum.
  return Keccak256::HashData(EthereumRLPEncodeBlock(chain_parameters));
}

}  // namespace somnia
#pragma once

#include "prism_stack.h"
#include "somnia/execution/evm_execution_environment.h"

#include <iostream>

struct PrismProgramState {
  somnia::prism::Stack::ProgramState stack;
  std::uint64_t dynamic_target;
};

// #define ADD_OP_DEBUG(op)
#define ADD_OP_DEBUG(op) std::cout << __LINE__ << ": " << (#op) << std::endl;

#define IS_TRUTHY(x) ((x) != 0)

#define HANDLE_EVM_ERROR(result_expr)     \
  {                                       \
    EvmResult<void> result = result_expr; \
    if (UNLIKELY(!result))                \
      return result.error();              \
  }

#define PRISM_TRY_CONSUME_GAS(gas_amount)                                         \
  {                                                                               \
    if (UNLIKELY(!executor.GetExecutionResourceManager().ConsumeGas(gas_amount))) \
      return EvmExecutionStatus::OUT_OF_GAS;                                      \
  }

#define ON_BLOCK_STARTED(block_id)                                                                 \
  {                                                                                                \
    std::cout << "Starting block " << (block_id) << std::endl;                                     \
    for (std::size_t i = 0; i < 16; i++) {                                                         \
      if (i + 1 < VirtualStack::Size(state.stack)) {                                               \
        std::cout << "\tstack: " << i << "   "                                                     \
                  << executor.GetStackEntryValue(VirtualStack::Peek(state.stack, i)).ToHexString() \
                  << std::endl;                                                                    \
      }                                                                                            \
    }                                                                                              \
  }

#define RUN_ADD(a, b, output) ((output) = (a) + (b))
#define RUN_MUL(a, b, output) ((output) = (a) * (b))
#define RUN_SUB(a, b, output) ((output) = (a) - (b))

#define RUN_DIV(a, b, output) \
  {                           \
    if (b == 0) {             \
      (output) = 0;           \
    } else {                  \
      (output) = (a) / (b);   \
    }                         \
  }

#define RUN_SDIV(a, b, output)                                                          \
  {                                                                                     \
    if (b == 0) {                                                                       \
      (output) = 0;                                                                     \
    } else {                                                                            \
      (output) = static_cast<uint256>(static_cast<int256>(a) / static_cast<int256>(b)); \
    }                                                                                   \
  }

#define RUN_MOD(a, b, output) \
  {                           \
    if (b == 0) {             \
      (output) = 0;           \
    } else {                  \
      (output) = (a) % (b);   \
    }                         \
  }

#define RUN_SMOD(a, b, output)                                                          \
  {                                                                                     \
    if (b == 0) {                                                                       \
      (output) = 0;                                                                     \
    } else {                                                                            \
      (output) = static_cast<uint256>(static_cast<int256>(a) % static_cast<int256>(b)); \
    }                                                                                   \
  }

#define RUN_EXP(a, exponent, output) (executor.RunEXP(a, exponent, output))

#define RUN_LT(a, b, output) \
  {                          \
    if ((a) < (b)) {         \
      (output) = 1;          \
    } else {                 \
      (output) = 0;          \
    }                        \
  }

#define RUN_GT(a, b, output) \
  {                          \
    if ((a) > (b)) {         \
      (output) = 1;          \
    } else {                 \
      (output) = 0;          \
    }                        \
  }

#define RUN_SLT(a, b, output)                              \
  {                                                        \
    if (static_cast<int256>(a) < static_cast<int256>(b)) { \
      (output) = 1;                                        \
    } else {                                               \
      (output) = 0;                                        \
    }                                                      \
  }

#define RUN_SGT(a, b, output)                              \
  {                                                        \
    if (static_cast<int256>(a) > static_cast<int256>(b)) { \
      (output) = 1;                                        \
    } else {                                               \
      (output) = 0;                                        \
    }                                                      \
  }

#define RUN_EQ(a, b, output) \
  {                          \
    if ((a) == (b)) {        \
      (output) = 1;          \
    } else {                 \
      (output) = 0;          \
    }                        \
  }

#define RUN_ISZERO(input, output) \
  {                               \
    if ((input) == 0) {           \
      (output) = 1;               \
    } else {                      \
      (output) = 0;               \
    }                             \
  }

#define RUN_AND(a, b, output) ((output) = (a) & (b))
#define RUN_OR(a, b, output) ((output) = (a) | (b))
#define RUN_XOR(a, b, output) ((output) = (a) ^ (b))

#define RUN_NOT(a, output) ((output) = ~(a))
#define RUN_BYTE(i, x, output) (executor.RunBYTE(i, x, output))

#define RUN_SHR(shift, value, output) ((output) = (value) >> (shift))
#define RUN_SHL(shift, value, output) ((output) = (value) << (shift))
#define RUN_SAR(shift, value, output) \
  ((output) = static_cast<uint256>(static_cast<int256>(value) >> shift))

#define RUN_KECCAK256(offset, length, output) \
  (HANDLE_EVM_ERROR(executor.RunKECCAK256(offset, length, output)))

#define RUN_ADDRESS(output) (executor.RunADDRESS(output))

#define RUN_ORIGIN(output) (executor.RunORIGIN(output))
#define RUN_BALANCE(address, output) (executor.RunBALANCE(address, output))
#define RUN_CALLER(value) (executor.RunCALLER(value))
#define RUN_CALLVALUE(value) (executor.RunCALLVALUE(value))
#define RUN_CALLDATALOAD(i, output) (executor.RunCALLDATALOAD(i, output))
#define RUN_CALLDATASIZE(output) (executor.RunCALLDATASIZE(output))
#define RUN_CALLDATACOPY(dest_offset, offset, size) \
  (HANDLE_EVM_ERROR(executor.RunCALLDATACOPY(dest_offset, offset, size)))
#define RUN_NUMBER(output) (executor.RunNUMBER(output))
#define RUN_TIMESTAMP(output) (executor.RunTIMESTAMP(output))
#define RUN_GASLIMIT(output) (executor.RunGASLIMIT(output))
#define RUN_PREVRANDAO(output) (executor.RunPREVRANDAO(output))
#define RUN_COINBASE(output) (executor.RunCOINBASE(output))
#define RUN_BLOCKHASH(blockNumber, output) (executor.RunBLOCKHASH(blockNumber, output))
#define RUN_SELFBALANCE(output) (executor.RunSELFBALANCE(output))
#define RUN_SIGNEXTEND(b, x, output) ((output) = Uint256SignExtend(b, x))
#define RUN_CHAINID(output) (executor.RunCHAINID(output))
#define RUN_GASPRICE(output) (executor.RunGASPRICE(output))

#define RUN_CODESIZE(output) (executor.RunCODESIZE(output))
#define RUN_CODECOPY(dest_offset, offset, size) \
  HANDLE_EVM_ERROR((executor.RunCODECOPY(dest_offset, offset, size)))

#define RUN_EXTCODESIZE(address, output) (executor.RunEXTCODESIZE(address, output))
#define RUN_EXTCODECOPY(address, dest_offset, offset, size) \
  (HANDLE_EVM_ERROR(executor.RunEXTCODECOPY(address, dest_offset, offset, size)))

#define RUN_RETURNDATASIZE(output) (executor.RunRETURNDATASIZE(output))
#define RUN_RETURNDATACOPY(dest_offset, offset, size) \
  (HANDLE_EVM_ERROR(executor.RunRETURNDATACOPY(dest_offset, offset, size)))

#define RUN_MLOAD(offset, value) (HANDLE_EVM_ERROR(executor.RunMLOAD(offset, value)))
#define RUN_MSTORE(offset, value) (HANDLE_EVM_ERROR(executor.RunMSTORE(offset, value)))
#define RUN_MSTORE8(offset, value) (HANDLE_EVM_ERROR(executor.RunMSTORE8(offset, value)))
#define RUN_MCOPY(dest_offset, offset, size) \
  (HANDLE_EVM_ERROR(executor.RunMCOPY(dest_offset, offset, size)))

#define RUN_SLOAD(key, value) (HANDLE_EVM_ERROR(executor.TryRunSLOAD(key, value)))
#define RUN_SSTORE(key, value) (HANDLE_EVM_ERROR(executor.TryRunSSTORE(key, value)))
#define RUN_TLOAD(key, value) (executor.RunTLOAD(key, value))
#define RUN_TSTORE(key, value) (HANDLE_EVM_ERROR(executor.RunTSTORE(key, value)))

#define RUN_GAS(output) (executor.RunGAS(output))

#define RUN_LOG0(offset, length) (HANDLE_EVM_ERROR(executor.RunLOG0(offset, length)))
#define RUN_LOG1(offset, length, topic0) \
  (HANDLE_EVM_ERROR(executor.RunLOG1(offset, length, topic0)))
#define RUN_LOG2(offset, length, topic0, topic1) \
  (HANDLE_EVM_ERROR(executor.RunLOG2(offset, length, topic0, topic1)))
#define RUN_LOG3(offset, length, topic0, topic1, topic2) \
  (HANDLE_EVM_ERROR(executor.RunLOG3(offset, length, topic0, topic1, topic2)))
#define RUN_LOG4(offset, length, topic0, topic1, topic2, topic3) \
  (HANDLE_EVM_ERROR(executor.RunLOG4(offset, length, topic0, topic1, topic2, topic3)))

#define RUN_CREATE(value, offset, size, output) \
  (HANDLE_EVM_ERROR(executor.RunCREATE(value, offset, size, output)))
#define RUN_CREATE2(value, offset, size, salt, output) \
  (HANDLE_EVM_ERROR(executor.RunCREATE2(value, offset, size, salt, output)))
#define RUN_CALL(gas, address, value, args_offset, args_size, ret_offset, ret_size, output)   \
  (HANDLE_EVM_ERROR(executor.RunCALL(gas, address, value, args_offset, args_size, ret_offset, \
                                     ret_size, output)))
#define RUN_DELEGATECALL(gas, address, args_offset, args_size, ret_offset, ret_size, output)   \
  (HANDLE_EVM_ERROR(executor.RunDELEGATECALL(gas, address, args_offset, args_size, ret_offset, \
                                             ret_size, output)))
#define RUN_CALLCODE(gas, address, value, args_offset, args_size, ret_offset, ret_size, output)   \
  (HANDLE_EVM_ERROR(executor.RunCALLCODE(gas, address, value, args_offset, args_size, ret_offset, \
                                         ret_size, output)))

#define RUN_STATICCALL(gas, address, args_offset, args_size, ret_offset, ret_size, output) \
  (HANDLE_EVM_ERROR(                                                                       \
      executor.RunSTATICCALL(gas, address, args_offset, args_size, ret_offset, ret_size, output)))
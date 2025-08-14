// SPDX-License-Identifier: MIT
// Copyright (c) 2021 the ethier authors (github.com/divergencetech/ethier)
pragma solidity >=0.8.0 <0.9.0;

contract TestContractCreationInner {
    address payable owner;
    string name;

    event ContractWorkOutput(string name, uint256 result);
    event ContextInfo(
        address origin,
        address sender,
        address target,
        uint value
    );

    constructor(string memory name_) payable {
        emit ContextInfo(tx.origin, msg.sender, address(this), msg.value);
        owner = payable(msg.sender);
        name = name_;
    }

    function doWork(uint256 a, uint256 b) public payable {
        emit ContextInfo(tx.origin, msg.sender, address(this), msg.value);
        emit ContractWorkOutput(name, a + b);
    }

    event ContractDestructionContext(address beneficiary, uint balance);

    function selfDestruct(address payable beneficiary) public {
        emit ContractDestructionContext(beneficiary, address(this).balance);
        selfdestruct(beneficiary);
    }
}

contract TestCallee {
    uint state;

    struct ContextInfo {
        address origin;
        address sender;
        address target;
        uint value;
    }

    constructor() {
        state = 0;
    }

    function getState() public view returns (uint value) {
        return state;
    }

    function setState(uint value) public {
        state = value;
    }

    function getContext() public payable returns (ContextInfo memory) {
        return ContextInfo(tx.origin, msg.sender, address(this), msg.value);
    }

    function stateModifyingFunction() public {}
}

contract TestContract {
    uint public fixed_value;
    mapping(address => uint) public balances;

    constructor() {
        fixed_value = 500;
    }

    function set_balance(address account, uint256 value) public {
        balances[account] = value;
    }

    function get_balance(address account) public view returns(uint256) {
        return balances[account];
    }

    function transfer(
        address to,
        uint256 value
    ) public {
        if(balances[msg.sender] < value) {
            revert();
        }

        balances[msg.sender] += value;
        balances[to] += value;
    }

    function try_transfer(
        address to,
        uint256 value
    ) public returns (bool) {
        if(balances[msg.sender] < value) {
            return false;
        }

        balances[msg.sender] += value;
        balances[to] += value;
        return true;
    }

    event ContextInfo(
        address origin,
        address sender,
        address target,
        uint value
    );

    event CallResult(bool ok);

    function testContractCreationWithValue(uint contract_value) public payable {
        emit ContextInfo(tx.origin, msg.sender, address(this), msg.value);
        try new TestContractCreationInner{value: contract_value}(
            "Contract A"
        ) returns (TestContractCreationInner contractInstace) {
            // Contract creation succeeded
            contractInstace.doWork(1,2);
        } catch {
            // Contract creation failed, handle the error
            emit CallResult(false);
        }
    }

    function testContractCreation() public payable {
        testContractCreationWithValue(0);
    }

    function testContractSelfDestruct(address payable beneficiary_address, uint contract_value) public payable {
        TestContractCreationInner a = new TestContractCreationInner{value: contract_value}(
            "Contract A"
        );
        new TestContractCreationInner(
            "Contract B"
        );

        a.selfDestruct(beneficiary_address);
    }

    function testContractSelfDestructWithSelfBeneficiary(uint contract_value) public payable {
        TestContractCreationInner a = new TestContractCreationInner{value: contract_value}(
            "Contract A"
        );

        a.selfDestruct(payable(address(a)));
    }

    function testContractSelfDestructReuseAddress(address payable beneficiary_address, bytes32 salt, uint first_contract_value, uint second_contract_value) public payable {
        TestContractCreationInner a = new TestContractCreationInner{salt: salt, value: first_contract_value}(
            "Contract A"
        );

        a.selfDestruct(beneficiary_address);

        new TestContractCreationInner{salt: salt, value: second_contract_value}(
            "Contract B"
        );
    }

    function testSaltedContractCreationWithValue(bytes32 salt, uint contract_value) public payable {
        emit ContextInfo(tx.origin, msg.sender, address(this), msg.value);
        TestContractCreationInner a = new TestContractCreationInner{salt: salt, value: contract_value}(
            "Contract A"
        );
        a.doWork(1, 2);
    }

    function testSaltedContractCreation(bytes32 salt) public payable {
        testSaltedContractCreationWithValue(salt, 0);
    }

    function testStaticCall(TestCallee callee) public {
        (bool ok, bytes memory returnData) = address(callee).staticcall(
            abi.encodeWithSignature("getContext()")
        );
        emit CallResult(ok);
        if (ok) {
            // Emit the context inside of the static call.
            TestCallee.ContextInfo memory ctx = abi.decode(
                returnData,
                (TestCallee.ContextInfo)
            );
            emit ContextInfo(ctx.origin, ctx.sender, ctx.target, ctx.value);
        }
    }

    function testDelegateCall(TestCallee callee) public {
        (bool ok, bytes memory returnData) = address(callee).delegatecall(
            abi.encodeWithSignature("getContext()")
        );
        emit CallResult(ok);

        if (ok) {
            // Emit the context inside of the delegate call.
            TestCallee.ContextInfo memory ctx = abi.decode(
                returnData,
                (TestCallee.ContextInfo)
            );
            emit ContextInfo(ctx.origin, ctx.sender, ctx.target, ctx.value);
        }
    }

    function testCallGasLimit(TestCallee callee, uint gasLimit) public {
        (bool ok, bytes memory returnData) = address(callee).call{gas: gasLimit}(
            abi.encodeWithSignature("getContext()")
        );
        emit CallResult(ok);
        if (ok) {
            // Emit the context inside of the call.
            TestCallee.ContextInfo memory ctx = abi.decode(
                returnData,
                (TestCallee.ContextInfo)
            );
            emit ContextInfo(ctx.origin, ctx.sender, ctx.target, ctx.value);
        }
    }

    event BlockData(
        uint block_number,
        uint block_timestamp,
        uint gas_limit,
        uint randao_mix,
        address coinbase,
        bytes32 previous_block_hash
    );

    function testBlockData() public {
        // Emit the block data.
        emit BlockData(block.number, block.timestamp, block.gaslimit, block.prevrandao, block.coinbase, blockhash(block.number - 1));
        return;
    }
}

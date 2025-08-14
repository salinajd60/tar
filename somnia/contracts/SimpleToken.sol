// SPDX-License-Identifier: MIT
// Copyright (c) 2021 the ethier authors (github.com/divergencetech/ethier)
pragma solidity >=0.8.0 <0.9.0;

contract SimpleToken {
    uint public maxTransfer;
    mapping(address => uint) public balances;

    constructor() {
        maxTransfer = 500;
    }

    function transfer(
        address to,
        uint256 new_value
    ) public virtual returns (bool) {
        /*if(new_value > maxTransfer) {
            return false;
        }*/

        balances[msg.sender] += new_value;
        balances[to] += new_value;
        return true;
    }
}

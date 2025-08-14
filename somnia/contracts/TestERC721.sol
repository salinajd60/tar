// SPDX-License-Identifier: MIT
pragma solidity ^0.8.20;

import "@openzeppelin/contracts/token/ERC721/ERC721.sol";
import "@openzeppelin/contracts/access/Ownable.sol";

contract TestERC721 is ERC721, Ownable {
    uint256 private _currentTokenId = 0; // Counter for token IDs

    constructor() ERC721("MyNFT", "MNFT") Ownable(msg.sender) {}

    /**
     * @dev Mints a new NFT to the specified address.
     * @param to The address that will receive the minted NFT.
     */
    function mint(address to) external onlyOwner {
        _currentTokenId += 1;
        _safeMint(to, _currentTokenId);
    }
}
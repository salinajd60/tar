import { ethers } from "ethers";

// Log all RPCs.
class LoggingProvider extends ethers.providers.JsonRpcProvider {
    perform(method, parameters) {
        console.log(">>>", method, parameters);
        return super.perform(method, parameters).then((result) => {
            console.log("<<<", method, parameters, result);
            return result;
        });
    }    
}

// Load the ethers provider.
const provider = new LoggingProvider(`http://34.54.54.137/`)

// This is one of the genesis accounts.
const privateKey1 = "0x55383fcc714e49b52290338a6b6714c7431904f9f227ae3291a1322f6e0bfa0b"
const address1 = ethers.utils.computeAddress(privateKey1)
const wallet1 = new ethers.Wallet(privateKey1, provider)
console.log("Address 1: ", address1);
const beforeBalance1 = await provider.getBalance(address1);
console.log("Balance 1:", beforeBalance1.toString());

// Send some money to another address.
const address2 = "0x870eaBd035c3f93A94cf6F12a67566a99Fc96Ba0";
console.log("Address 2: ", address2);
const beforeBalance2 = await provider.getBalance(address2);
console.log("Balance 2:", beforeBalance2.toString());

// Send the transaction.
const transaction = await wallet1.sendTransaction({
    to: address2,
    value: ethers.utils.parseEther("1")
})

// And wait for the result.
const receipt = await transaction.wait()
console.log("Submitted transaction:", transaction)
console.log("With receipt:", receipt)

// Get the block that the transaction was completed in.
const block = await provider.getBlock(receipt.blockNumber);
console.log('Block details:', block);

// Lookup the balance of our account.
const afterBalance1 = await provider.getBalance(address1);
console.log("Balance 1 (before): ", beforeBalance1.toString());
console.log("Balance 1 (after):  ", afterBalance1.toString());

// Lookup the balance of the receiver account.
const afterBalance2 = await provider.getBalance(address2);
console.log("Balance 2 (before): ", beforeBalance2.toString());
console.log("Balance 2 (after):  ", afterBalance2.toString());
import { ethers } from "ethers";

// Load the ethers provider.
const provider = new ethers.providers.JsonRpcProvider(`https://dream-rpc.somnia.network`)

// This is one of the genesis accounts.
const privateKey = "0x55383fcc714e49b52290338a6b6714c7431904f9f227ae3291a1322f6e0bfa0b"
const wallet = new ethers.Wallet(privateKey, provider)

async function sendTransaction(address) {
    // Send some money.
    const beforeBalance = await provider.getBalance(address);

    // Send the transaction.
    console.log(`Sending money to ${address}`)
    const transaction = await wallet.sendTransaction({
        to: address,
        value: ethers.utils.parseEther("1000000")
    })

    // And wait for the result.
    const receipt = await transaction.wait()
    console.log("Submitted transaction:", transaction)
    console.log("With receipt:", receipt)

    // Lookup the balance of the receiver account.
    const afterBalance = await provider.getBalance(address);
    console.log("Balance (before): ", beforeBalance.toString());
    console.log("Balance (after):  ", afterBalance.toString());
}

// Ignacio
await sendTransaction("0xC4a4309809A7103CffBAbb99338e0786FA59955E")

// Rob
await sendTransaction("0x02fBf022133530e6bDa6fb09c24336b22Af5dA9A")

// Pete
await sendTransaction("0x47251B3b72B134F34C31F364A90DC85356151c05")

// Limechain
await sendTransaction("0x78Ca86e8133Ef9368b4537879Cf2F38fdDbb636B")

// Status check
await sendTransaction("0x665053Efa9922e6CA9fA600d7F1f423f3Cf4a1D2")

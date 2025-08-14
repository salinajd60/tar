import { ethers } from "ethers";

const sleep = ms => new Promise(r => setTimeout(r, ms));
const assert = (condition, message) => {
    if(!condition){
        throw new Error(`Assertion failed. ${message}`)
    }
}

// Load the ethers provider.
const provider = new ethers.providers.JsonRpcProvider(`http://127.0.0.1:9502`)
provider._maxFilterBlockRange = 1000;

// This is one of the genesis accounts.
const privateKey = "0xe4f78d51b318e21dc18d3ca5e4a8751bdd6fedbe94d9987b10672ee80356dee4"
const address = ethers.utils.computeAddress(privateKey)
const wallet = new ethers.Wallet(privateKey, provider)
console.log("Address: ", address);

async function nativeTransferTransaction() {
    // Send some money to another address.
    const receiverAccount = "0xDE40f7020Fa125A7291E92175cDa1cf5aB149292";

    // Send the transaction.
    const transaction = await wallet.sendTransaction({
        type: 2,
        to: receiverAccount,
        value: ethers.utils.parseEther("10000000000")
    })

    // And wait for the result.
    const receipt = await transaction.wait()
    console.log("Submitted transaction:", transaction)
    console.log("With receipt:", receipt)

    // Get the block that the transaction was completed in.
    const block = await provider.getBlock(receipt.blockNumber);
    console.log('Block details:', block);

    // Lookup the balance of our account.
    const ourBalance = await provider.getBalance(address);
    console.log("Our balance:", ourBalance.toHexString());

    // Lookup the balance of the receiver account.
    const receiverBalance = await provider.getBalance(receiverAccount);
    console.log("Receiver balance:", receiverBalance.toHexString());
}

async function lookupLogs() {
    // Define block range
    const fromBlock = 0;  // Start block
    const toBlock = 15001000;    // End block

    // Define the filter
    const filter = {
        fromBlock: fromBlock,
        toBlock: toBlock,
        address: "0x08184367574fb08a5eb4623542e20e22f1f0188f",
        topics: [
            ethers.utils.id("Transfer(address,address,uint256)")
        ]
    };

    // Fetch the logs
    const logs = await provider.getLogs(filter);
    console.log("Logs: ", logs);
}

async function runLogFilter() {
    // Get the latest block number.
    const latestBlockNumber = await provider.getBlockNumber();

    // Create the filter, from 1000 blocks ago to the latest block data.
    var minimumBlockNumber = latestBlockNumber - 1000;
    if(minimumBlockNumber < 0){
        minimumBlockNumber = 0;
    }
    const filter = {
        fromBlock: ethers.utils.hexValue(minimumBlockNumber),
        toBlock: "latest",
        address: "0x08184367574fb08a5eb4623542e20e22f1f0188f",
        topics: [
            ethers.utils.id("Transfer(address,address,uint256)")
        ],
      };
      
    // Then create the filter.
    const filterId = await provider.send("eth_newFilter", [filter]);
    console.log(`The filter ID is: ${filterId}`);

    // Poll the filter.
    let totalNumLogs = 0;
    for(var i = 0; i < 5; i++) {
        const filterChanges = await provider.send("eth_getFilterChanges", [filterId]);
        console.log(filterChanges.length);
        totalNumLogs += filterChanges.length;
        await sleep(2000);
    }
    assert(totalNumLogs > 0);

    // Then remove the filter.
    const result = await provider.send("eth_uninstallFilter", [filterId]);
    console.log(`Uninstall: ${result}`)
    assert(result)
}

async function runCallTracer() {
    // Get the latest block number.
    const latestBlockNumber = await provider.getBlockNumber();

    // Find the first block with any transaction.
    var transactionHash = null;
    for(var blockNumber = latestBlockNumber; blockNumber > 0; blockNumber--){
        const block = await provider.getBlock(blockNumber);
        if(block.transactions.length > 0){
            transactionHash = block.transactions[0];
            break;
        }
    }
    if(transactionHash == null){
        console.log("No transactions found");
        assert(false)
    }

    // Then call the tracer on this transaction.
    const traceResult = await provider.send("debug_traceTransaction", [transactionHash, {
        "tracer": "callTracer"
    }]);
    assert('gas' in traceResult)
}

async function runPrestateTracer() {
    // Get the latest block number.
    const latestBlockNumber = await provider.getBlockNumber();

    // Find the first block with any transaction.
    var transactionHash = null;
    for(var blockNumber = latestBlockNumber; blockNumber > 0; blockNumber--){
        const block = await provider.getBlock(blockNumber);
        if(block.transactions.length > 0){
            transactionHash = block.transactions[0];
            break;
        }
    }
    if(transactionHash == null){
        console.log("No transactions found");
        assert(false)
    }

    // Then call the tracer on this transaction.
    const traceResult = await provider.send("debug_traceTransaction", [transactionHash, {
        "tracer": "prestateTracer",
        "tracerConfig": {
            "diffMode": true
        }
    }]);
    assert('pre' in traceResult)
    assert('post' in traceResult)
}

async function runTest(testName, testFunction){
    console.log(`Starting test ${testName}`)
    try {
        await testFunction()
    }catch(error) {
        console.log(`Test ${testName} failed.`);
        throw error;
    }
}

// Run all of the tests.
await runTest("nativeTransferTransaction", nativeTransferTransaction)
await runTest("lookupLogs", lookupLogs)
await runTest("runLogFilter", runLogFilter)
await runTest("runCallTracer", runCallTracer)
await runTest("runPrestateTracer", runPrestateTracer)
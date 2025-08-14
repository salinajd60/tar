# Load testing a Somnia network

This document describes how to run a load test against an existing Somnia cluster using the Somnia tool.
This is not the method the development team uses to run scale tests, but rather a method to manually apply
load to an existing Somnia cluster.

This load testing method:

1. Locally creates a list of user accounts.
2. Funds all users in that list using a single wallet.
3. Runs a load testing tool to run transactions which randomly send native tokens between those funded accounts.

This document assumes you have the Somnia binary installed and on your PATH as `somnia`. See `deploy.md` for details.
This is an extension of that guide.

## 0.  Do this first

Run the instructions under the `Setup` in [deploy.md](deploy.md#Setup)

## 1. Locally create a list of user accounts

The first step is to locally create a set of user accounts to use for the test:

```
somnia \
    test \
    create-test-user-set \
    --num-test-users 1000 \
    --output-path test_user_set.bin
```

## 2. Fund all users in that list using a single wallet

The second step is to fund all of those accounts that you created. To do this we:

1. Create a new set of private keys, for a new account:

  ```
  somnia \
        generate-private-keys \
        --output-file keys.json
  ```

2. Fund the address that that command printed out, via external means. 

An external mean could be through the use of metamask.  Once installed, you either navigate your browser to https://somnia-devnet.socialscan.io/ and click on "Add Somnia Devnet Network"
or you can click on "Add a custom network" in metamask and enter the following parameters:

```
Network name: Somnia
default RPC URL https://dream-rpc.somnia.network
Chain ID 50311
Currency Symbol STT
Block Explorer URL: https://somnia-devnet.socialscan.io/
```

You can also add the account for the address printed out in the previous by opening keys.json and copying the `ecdsa_key`.  Then navigate to your metamask, select the account drop down, click "Add account or hardware wallet", select "Import Account" and paste the `ecdsa_key`.

To Fund the account you can grab one of the `ecdsa_key`s found within the [genesis_state.md](../somnia/genesis/genesis_state.cc) file in this repo.  You can add that account to metamask following the same instructions for adding the `ecdsa_key` from the previous paragraph.

Once both accounts have been added to metamask, you can transfer funds between the two of them.

3. Run a command which funds all of the test users using this new account. You need to
   pass in the RPC URL of the websocket connection of your cluster.

  ```
  somnia \
      test \
      fund-test-user-set \
      --test-user-set-path test_user_set.bin \
      --rpc-websocket-url $WEBSOCKET_URL \
      --wallet-keys-path keys.json \
      --value-per-account "0x10000000000000000000000000"
  ```

## 3. Start the load tester

We then start the load tester, which will send random transactions between the new accounts:

  ```
  somnia \
      test \
      load-tester \
      --test-user-set-path test_user_set.bin \
      --rpc-websocket-url $WEBSOCKET_URL \
      --use-bls-flow false \
      --num-generated-transactions-per-second 1000 \
      --use-native-transaction-generator true
  ```

You should then see the transactions in the metrics of the cluster.
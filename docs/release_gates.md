# Mainnet Release Gates

The following are steps developers are expected to follow before committing changes to Somnia and deploying changes to the Mainnet.

0. **Deploy to Devnet** (_Optional_) 
    - Devnet would ideally be used during development to test the feature before merging.

1. **Merge your changes to `main`**
    
2. **Check for passing `main` CI**
    - This includes all tests passing on ASAN, TSAN, UBSAN.
    - If tests are flaking, assess whether it is more likely an issue of Somnia or of the test harness/configurations.
        - If the former, this should be considered a bug, which should be fixed in `main` before proceeding.
          - Otherwise, keep track of them in [Trello](https://trello.com/b/CeQCZVGE/somnia-core-dev) and prioritise addressing them if possible.

3. **Have one successful nightly**, which includes:
    - Fluffy
    - Testnet replay
        - Run with and without Prism enabled. Even if not enabled in mainnet, Prism errors can still point to non-deterministic divergence issues (e.g. Sink)
        - Note: We should run keep running replays against our current Testnet history until we have enough blocks on the new post-reset testnet.
    - Mainnet replay 
        - To the latest backed-up block
    
    note that nightlies can also be triggered manually from [GitHub Actions](https://github.com/somnia-chain/somnia/actions/workflows/nightly.yml).

4. **Deploy to Testnet**
    - If changes require feature flag/local parameters adjust rollout script accordingly in the [`somnia-infra`](https://github.com/somnia-chain/somnia-infra) repo, and enable on at least one validator node if possible.
    - Check for no stability issues for 48 hours.

5. **Deploy to Mainnet**
    - This should ideally be done in office hours only, to ensure we have engineers available to assist if there are any issues with the build.



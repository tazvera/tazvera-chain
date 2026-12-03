# Pre-Testnet Checklist

This checklist determines whether starting the testnet is authorized. Check an item only after its evidence has been recorded. A successful build or running on one machine alone is not sufficient.

## 1. Code and security

- [ ] The behavior of `--listen-on <IPv4-address>` has been checked. It sets the listener address with `--serve <port>` or `--listen <port>`; the default is `127.0.0.1`.
- [ ] `--produce-every <seconds>` is available with `--serve`; when the producer API mode is enabled with `--api`, valid signed transactions from `POST /tx` are selected from the mempool for blocks. Without that mode, scheduled blocks may be empty. The CLI's `--every <seconds>` is only the `--peer` reconnect interval, not the block-production interval.
- [ ] **F7 slot skipping is implemented:** a later configured producer can produce after a full slot interval has elapsed since the parent block. Verify this across multiple machines and clock-skew cases. This is not consensus/finality and does not guarantee progress when no eligible producer is online.
- [ ] **F4 is partial:** inbound per-source attempt throttling/failure cooldown and outbound exponential retry backoff exist. Global work budgets, authenticated-identity sync budgets, and redundant-sync cooldown remain open; do not mark F4 complete.
- [ ] All new and existing network tests have been run; no test has been removed, skipped, or changed to use a weaker assertion.
- [ ] Build and test results are recorded for Linux and Windows; sanitizer/fuzz tests pass where applicable.
- [ ] The help/usage and error behavior for `--listen-on`, `--peer <IPv4>:<port>`, TLS options, and `--produce-every` are correct.

## 2. Testing on two separate machines

- [ ] Two separate computers on the same home Wi-Fi/LAN can connect using each other's LAN addresses.
- [ ] Both nodes have the same genesis commitment; sync is rejected for an incorrect genesis.
- [ ] Both nodes complete hello/authentication and check the expected identity/chain information of the other.
- [ ] After a block is produced on one node, the other syncs it; both chain files and heights have been checked.
- [ ] Disconnect/reconnect, slow peer, invalid message, and sync interruption tests have been run; the node does not hang or corrupt the chain.
- [ ] The LAN test is performed with mutual TLS 1.3 using operator-managed certificates and explicit peer fingerprint/CA trust. TLS failure must not fall back to plaintext.

## 3. Run instructions

- [ ] A second person followed `docs/RUN-A-NODE.md` from beginning to end without verbal help from the author and successfully ran a node.
- [ ] That person also ran two nodes and completed sync and shutdown.
- [ ] The flags, ports, file names, and expected output used in the instructions match the current code.
- [ ] Windows and Linux instructions have been verified separately where supported; any unverified platform is clearly identified.

## 4. Testnet limitations — read before starting

- [ ] **Test data only:** balances/transactions have no declared economic value and there is no real-world payment path; do not treat them as payments or funds.
- [ ] The local prototype transfer is not presented as a real payment or wallet/payment service.
- [ ] **TLS is opt-in:** peer traffic is encrypted only when both nodes are correctly configured with TLS 1.3 and explicit trust. Never expose plaintext peer traffic to an untrusted network.
- [ ] **No consensus:** production-grade consensus/finality between nodes does not exist. Seeing the same chain or completing sync does not guarantee a canonical chain/finality.
- [ ] The testnet is not presented as a production, secure, decentralized, or economically usable network.

## 5. If something goes wrong

- [ ] **Node stopped:** Save the complete terminal error/log; stop the process normally and check by restarting it with the same configuration. If it repeatedly crashes, stop the testnet and file an issue.
- [ ] **Sync did not happen:** Check both nodes' genesis commitments, listen address/port, LAN connectivity, firewall, peer command, and logs. Do not combine chain files until a different genesis or incorrect port has been corrected.
- [ ] **Chain file corrupted:** Stop the node and preserve a copy of the damaged file. Create a new test chain only after confirming that the data is disposable; do not silently overwrite/delete the damaged file. Keep the required logs and file separately.
- [ ] **Unexpected block/height or protocol error:** Stop the testnet, preserve both nodes' logs and chain-file copies, and do not treat it as normal behavior before understanding the cause.
- [ ] Do not mark the checklist complete until the cause and resolution of the problem have been recorded.

## 6. Final authorization

- [ ] Evidence for all applicable items above is recorded, and there are no unresolved critical/high security issues.
- [ ] The responsible reviewer has explicitly authorized starting the testnet.

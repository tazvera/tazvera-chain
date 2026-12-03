# Guide to Running TAZVERA Nodes on Two Machines

This guide describes a controlled two-machine connectivity test on a trusted private LAN/Wi-Fi. Remote IPv4 dialing is implemented: `--peer <A_LAN_IP>:<PORT>`. This feature and TLS still require a recorded real two-machine test before any testnet-readiness claim. Do not open a port to the public internet.

## Supported addressing

- `--listen-on <A_LAN_IP>` binds the server to machine A's LAN interface with `--serve <PORT>`.
- `--peer <A_LAN_IP>:<PORT>` connects from B to A. The legacy `--peer <PORT>` form remains loopback-only.
- Only dotted-quad IPv4 is supported; DNS names and IPv6 are not supported.
- Use TLS 1.3 with operator-managed certificate/key and peer fingerprint or CA trust as documented in `docs/RUN-A-NODE.md`. Do not use plaintext over an untrusted network.

## Find the LAN address

On Windows machine A, run `ipconfig` in Command Prompt and note the Wi-Fi adapter's IPv4 Address (for example, `192.168.1.25`). On Linux, run `ip addr` and use the `inet` address of the connected Wi-Fi interface. Do not use `127.0.0.1`, a VPN address, or a virtual adapter address. Both machines must be on the same trusted LAN; guest Wi-Fi/client isolation may block connections.

## Two-machine commands

Use compatible binaries built from the same commit and the same genesis pin on both machines. Replace `<pin>` and the IP placeholders with real values.

**Machine A — server:**

```sh
taznode --chain a.json --expect-genesis <pin> --serve 7001 --listen-on <A LAN address>
```

Keep A's terminal open. Use the LAN address of A's connected LAN interface. Port 7001 must be available.

**Machine B — peer:**

```sh
taznode --chain b.json --expect-genesis <pin> --peer <A LAN address>:7001
```

**Important:** For an actual LAN test, add the TLS certificate/key and peer-trust flags to both commands. See section 6 of `docs/RUN-A-NODE.md` for the exact mutual-TLS syntax. Use separate chain files on A and B and verify the same genesis pin.

## LAN checks

1. Confirm both machines are on the same trusted private LAN. Check Wi-Fi/SSID, guest network, subnet, VPN, and router client/AP isolation; ping being blocked alone does not prove TCP failure.
2. Run the node on A with `--serve 7001 --listen-on <A LAN address>` and confirm the log shows a successful bind/listen.
3. In A's Windows Firewall, allow inbound TCP 7001 only on the trusted Private network. Do not turn off the firewall entirely; remove the temporary rule after testing.
4. In B's command, provide A's correct LAN IP and the same port, with the matching TLS trust configuration. Do not configure internet port forwarding on the router.
5. If the connection fails, check in order: is the node running? Is the LAN IP correct? Is the port the same and available? Is the firewall rule on the correct profile/port? Are the binaries from the same compatible commit? Then check both logs.

## Optional localhost regression test

Open two terminals and use separate copies of the chain.

Server terminal:
```sh
taznode --chain a.json --expect-genesis <pin> --serve 7001
```

Peer terminal:
```sh
taznode --chain b.json --expect-genesis <pin> --peer 7001
```

Check for successful connection/sync logs in both terminals. B's height will increase only when A has blocks beyond B's. Both files must have the same genesis pin. The exact executable path depends on your build; on Windows, normally use `build/taznode.exe`.

## Security

This is a development test: balances/transactions are test data only, with no economic value and no payment service. Do not share private keys/seeds. TLS 1.3 is available when configured with `--tls-cert`, `--tls-key`, and exactly one of `--tls-fingerprint` or `--tls-ca`. A real two-machine TLS test is still required. Do not expose the node on public Wi-Fi or the public internet.

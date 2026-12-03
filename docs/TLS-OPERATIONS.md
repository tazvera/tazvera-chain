# TLS 1.3 node operations

This guide configures the existing mutual-TLS transport in `taznode`. Both peers must use TLS; a TLS node cannot sync with a plaintext node.

TLS protects the peer connection. It does not add consensus, finality, peer discovery, or protection against a compromised host. Keep the chain's application identity checks enabled as well.

## Requirements

- OpenSSL 3.x on the machine building the node.
- One PEM certificate and matching PEM private key for each node.
- Exactly one peer trust mode on each node: `--tls-fingerprint` or `--tls-ca`.
- TLS 1.3 is enforced; older TLS versions are not negotiated.
- Encrypted private-key PEM files are rejected; the node never prompts for a passphrase. Protect the required unencrypted PEM with strict OS file permissions, and never commit or send it.

## Option A: pin the exact peer certificate

This is the simplest mode for a small, manually managed set of nodes. Each node pins the other node's leaf certificate fingerprint. A self-signed certificate is acceptable because the exact certificate is pinned.

Create a separate certificate and key on each machine. Example for node A:

```sh
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 \
  -keyout node-a.key -out node-a.crt -days 365 -nodes \
  -subj "/CN=tazvera-node-a" \
  -addext "basicConstraints=critical,CA:FALSE" \
  -addext "keyUsage=critical,digitalSignature" \
  -addext "extendedKeyUsage=serverAuth,clientAuth"
chmod 600 node-a.key
openssl x509 -in node-a.crt -outform DER | openssl dgst -sha256
```

Repeat on node B with different filenames and a different common name. Copy only the 64 hexadecimal SHA-256 characters printed for node A to node B, and vice versa. Do not copy either private key.

Start node A as the server (replace the placeholders with the real chain file, genesis pin, node B fingerprint, and peer identity):

```sh
taznode --chain node-a-chain.json --expect-genesis <GENESIS_64_HEX> \
  --serve 7001 --listen-on 0.0.0.0 --tls-cert node-a.crt --tls-key node-a.key \
  --tls-fingerprint <NODE_B_CERT_SHA256_64_HEX> \
  --require-identity --identity node-a-identity.key \
  --allow-peer <NODE_B_40_HEX_ADDRESS>
```

Connect node B:

```sh
taznode --chain node-b-chain.json --expect-genesis <GENESIS_64_HEX> \
  --peer <NODE_A_IPV4>:7001 --tls-cert node-b.crt --tls-key node-b.key \
  --tls-fingerprint <NODE_A_CERT_SHA256_64_HEX> \
  --require-identity --identity node-b-identity.key \
  --allow-peer <NODE_A_40_HEX_ADDRESS>
```

The server's `--allow-peer` list must contain the connecting node's application identity address. If you rotate a certificate, update the other node's fingerprint before reconnecting.

## Option B: trust a private CA

Use this mode when a CA issues and rotates certificates for a managed group of nodes.

- Put the trusted CA certificate(s) in a PEM bundle on each node.
- Issue each node a certificate with the correct key usage: the server certificate needs `serverAuth`; client certificates need `clientAuth`. Nodes act as both client and server, so using both extended key usages is suitable.
- By default, the server certificate must contain the connecting `--peer` IPv4 address as an IP entry in `subjectAltName`. To verify a DNS identity instead, pass `--tls-server-name node-a.example.com` with `--peer` and `--tls-ca`; the socket still connects to the IPv4 address, while TLS sends DNS SNI and verifies the DNS subjectAltName. The library API uses `TlsConfig::peer_name` for the same purpose.
- The client verifies both the CA chain and the server's DNS/IP identity. The server verifies the connecting client's CA chain. Keep `--require-identity` and `--allow-peer` enabled to authorize the application-level node key too.

Server:

```sh
taznode --chain node-a-chain.json --expect-genesis <GENESIS_64_HEX> \
  --serve 7001 --listen-on 0.0.0.0 --tls-cert node-a.crt --tls-key node-a.key --tls-ca trusted-ca.pem \
  --require-identity --identity node-a-identity.key \
  --allow-peer <NODE_B_40_HEX_ADDRESS>
```

Client:

```sh
taznode --chain node-b-chain.json --expect-genesis <GENESIS_64_HEX> \
  --peer <NODE_A_IPV4>:7001 --tls-server-name node-a.example.com \
  --tls-cert node-b.crt --tls-key node-b.key --tls-ca trusted-ca.pem \
  --require-identity --identity node-b-identity.key \
  --allow-peer <NODE_A_40_HEX_ADDRESS>
```

Do not use a broad public CA bundle as a substitute for an authorization policy. The TLS server accepts any client certificate chaining to the configured CA; the signed application identity and allowlist determine which node key is permitted.

## Operational checks

1. Check the peer's certificate fingerprint out of band before pinning it.
2. Keep private keys readable only by the node's operating-system account.
3. Restrict the node port with the host firewall; expose only the interface and port you intend.
4. Confirm both ends use the same trust model. A fingerprint on one side and a CA on the other is not a matching configuration.
5. Test a wrong fingerprint, wrong CA, wrong DNS/IP name, plaintext connection, and stalled handshake before using a deployment.
6. Keep a recovery copy of certificates, CA trust bundle, and configuration. Plan certificate rotation before expiry.

TLS is not a consensus or finality mechanism. This prototype is not approved for public testnet or mainnet value-bearing use.

# F4 — Process-wide inbound sync work budget

## Behavior

The node applies one process-local aggregate budget to inbound block payloads before JSON parsing or chain validation. The same budget is shared by all peer sessions in this node process.

- Maximum inbound block payload bytes: 32 MiB per 60-second fixed window.
- Maximum inbound block-work units: 800 per 60-second fixed window.
- Every bulk-sync block is charged before parsing. A same-height fork exchange is charged for the local prefix replay (`chain.height()` work units) plus the received tip payload, because fork comparison rebuilds the local prefix before validating the peer tip.
- A rejected charge is atomic: neither counter changes, and the rejected payload is not parsed or validated.
- Existing per-session limits remain: at most 200 bulk-sync blocks, a 60-second absolute deadline, and a 4 MiB local byte budget.
- Same-height fork-tip exchange has its own absolute 60-second deadline covering the complete exchange, preventing a peer from keeping it open by trickling small messages.

## Scope and limitations

This is a process-local resource budget, not a network-wide quota or a consensus rule. It resets when the node process restarts. It does not prevent Sybil identities, outbound sync work, or non-sync API work from consuming resources. The current node handles peer sessions sequentially; the budget object is shared by the outbound polling and inbound serving paths.

When the aggregate budget is exhausted, further inbound block parsing is refused until the fixed window resets. Operators should expect a later peer poll to resume sync.

The 800-unit cap also means a same-height fork comparison is refused if its replay cost exceeds the remaining window budget. If local chain height itself exceeds 800 blocks, that fork comparison cannot fit even in a fresh window; it remains unavailable until the implementation replaces full-prefix replay with an incremental method or a separately measured safe cap. Normal higher-height block catch-up is unaffected. This is an explicit liveness limitation of the current fork-comparison algorithm.

The defaults are prototype code constants, not a claim that these values are optimal for public testnet traffic. Tune them only with recorded resource measurements and tests.

## Validation

Unit tests cover aggregate byte and block caps, atomic rejection, exact fixed-window reset, oversized payloads, and multi-block fork-replay charges. CI must pass before this change is merged.

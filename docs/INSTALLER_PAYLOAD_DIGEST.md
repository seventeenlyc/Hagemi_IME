# Protected payload SHA-256 prerequisite

This isolated native slice verifies one candidate file's exact byte size and SHA-256 through the handle owned by ProtectedRoot. No path reopening, file writes, registration, manifest parsing or installer authorization. The expected digest must come from a separately authenticated release manifest; the caller must check its entire allowlisted inventory, hold the product lease, recover the journal and keep the guard alive until protected operations finish. Trusted privileged actors and power-loss recovery remain outside this slice. All failures are false, and the caller must stop; a failed check may retain a held handle until the guard is destroyed. Nonempty files up to 1 GiB only. No user-PC tests.

The hosted Windows test uses a fresh RUNNER_TEMP directory and actual BCrypt SHA-256 across multiple chunks, rejects incorrect size/digest and same-size changes, and asserts ordinary write/rename attempts fail while the guard holds the payload.

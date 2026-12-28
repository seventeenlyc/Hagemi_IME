# Actual protected generation slot transitions

The stable leased HagemiIME container is not a generation. The only movable
generation leaves in this slice are active, parked and staged. Each before
state is independently verified against the expected manifest digests, and the
durable journal must match the exact pending move intent. The source generation
proof is released only for the rename itself, with the stable lease and all
other generation proofs retained. The operation uses a same-container Windows
rename without replacement or cross-volume copy; it reopens and authenticates
the entire resulting inventory before acknowledging completion. Failed moves
are conservatively ambiguous and require explicit journal reconciliation, not
an implicit retry. This code never removes a generation or writes registry
state.

The caller must authenticate the release digest(s) independently of the
generation and hold the genuine product lease. A real registration observer
must independently report the absent state both before and after the
transition. The hosted test supplies an explicitly synthetic registration
observer but performs actual filesystem moves, durable record writes and
whole-generation verification. All writes are to a newly owned RUNNER_TEMP
fixture. This is not a production installer executable; OS root binding,
registration adapter, authenticated packaging, cleanup and NSIS integration
remain separate gates. No actual user-machine installation or formal release.

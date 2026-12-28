# Terminal journal turnover

The journal cannot be deleted to begin another installation. A distinct
explicit terminal rollover may replace a valid committed/reverted record with
a valid forward/ready/0 record with a fresh nonce, using the same atomic
compare-and-replace and readback implementation as normal journal writes.
Normal `write` and `legal_successor` still reject cross-transaction changes.

The caller must hold the authenticated exclusive product lease from
independent complete-generation and exact dual-architecture registration
observation through replacement. The observed active and registration
digests must both equal the old terminal's retained generation and the new
record's previous digest; no parked generation may remain. The staged slot
must match the new incoming digest (or be absent for removal). An explicit
new request may reuse an already fully verified staging directory of exactly
that digest. No unknown, incomplete, foreign or unverified state is absence.

The store only validates evidence and atomically replaces the record. It
does not stage/delete anything or write registration. A crash before
replacement can leave a staged directory that the old terminal does not
recognize; do not blindly advance the old transaction. Explicitly reverify
the intended new transaction and current evidence; if the store is blocked
by a stranded temporary record or ambiguous state, stop for recovery. No
automatic deletion of a stranded temporary record. A new nonce only needs
to differ from the current terminal at this layer; the trusted caller must
generate a fresh unique nonce.

The existing leased session/production entry point is not changed by this
slice. The actual digest observer and lease-bound coordinator rollover
integration remain required. Test evidence is synthetic and actual journal
filesystem replacement is exercised only in an isolated hosted fixture.

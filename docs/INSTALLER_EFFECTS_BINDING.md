# Installer session: borrowed lease and registration evidence

This slice binds trusted in-process `Effects` callbacks to the single
`LeasedBackend`-owned operation lease. The callback receives a const reference
only for its synchronous call, with no public getter or ownership transfer.
Do not retain it. This is a C++ trusted-code contract, not containment of
untrusted code. An observer may run for an admissible initial record before
journal creation; afterward it must match the exact durable record.

A real observer must examine both COM architecture views, reject user
shadows, verify the exact product profile and exact DLL paths under active,
and obtain the authenticated active generation under held file guards.
`registration_image` only maps that evidence: complete absence to absent,
complete owned to the proven previous/incoming active image, and all
partial/unknown/foreign cases to no observation. It cannot itself read the
registry or authenticate files.

The existing journal ordering remains canonical (unregister, retire, publish,
register; reverse for rollback). Partial registration does not authorize
replay or automatic rollback. There is no new production mutation entry,
registry effect, cleanup policy, or installer. In particular opening a
second transaction after terminal cleanup needs a separately validated
durable journal rollover; no manual deletion of the journal is allowed.

Hosted session tests exercise each callback with the actual held lease and
the existing persistent coordinator, with synthetic registration effects.
The classification matrix exhausts the supported evidence combinations.

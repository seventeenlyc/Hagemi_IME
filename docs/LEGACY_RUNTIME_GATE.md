# Legacy runtime gate integration (086)

The pinned Weasel patch now moves service Rime setup/initialize and deployer
construction/deployer_initialize inside the shared resource lease. The
persistent lock file remains in the fixed Hagemi profile namespace. A service
owns the resource exclusively through finalize. Maintenance closes admission
first, then only a verified local product service may be asked to finalize.
Actual resource acquisition is mandatory even after an acknowledgement.
Release is followed by a verified resume request; a server-side retry timer
also handles a vanished deployer. No cross-session process is terminated.

The ordinary first-run coordinator now requires the actual Rime readiness
reply on the same verified pipe connection. A process/pipe alone is not proof.
The product user-data path uses the OS known folder rather than a registry
override. The existing hosted synthetic smoke is confined to the prescribed
workspace output directory, under an isolated nested profile and gate; it
cannot be used to access the ordinary profile. It is not an actual ordinary
account or physical desktop test.

The current scope retains the visible modal dictionary maintenance behavior;
short operation-specific dictionary leases and desktop acceptance remain
follow-up work. The synthetic test adds actual service lock lifetime/readback
after its owned process exits. The existing low-level test extends admission
handoff and exact held-profile checks. Actual standard-user service/deployer
contention, sustained TIP + service, first-run installation, physical keyboard
and real original Weasel coexistence are still required. No candidate is
approved for trial or public publication on these tests alone.

# Hosted exact first-run closure

This slice consumes a pinned, independently verified main-branch runtime ZIP
and builds the launcher from the same clean canonical commit. The exact
91-member manifest and input SHA-256 are read back before the hosted-only
embedded setup is built. The 85- and 89-member historical profiles remain
unchanged; owner-trial and public release builds cannot consume the new 91
profile yet.

The disposable Windows runner installs the candidate, launches two fresh
temporary nonadministrator accounts with verified Medium IL and loaded
profiles, executes the installed first-run binary, checks the untouched
language metadata and targeted TIP append together with an actual verified
Rime service readiness reply, verifies exact defaults/old configuration,
retries without replacing the service, and invokes the actual deployer while
that service runs. The disposable user changes a separate UI configuration;
the old compiled output must remain unchanged before deployment and must
contain the new value afterward, rejecting a no-op deployer. The original
configuration bytes and sentinel are rechecked at all three stages. A
same-PID readiness response and real resource conflict must recur after
deployment. This proves an actual rebuilt output and recovery, but does not
independently trace the intermediate resource owner. The contained process job allows cleanup to
terminate only owned descendants, and checked cleanup precedes uninstall.

No actual physical keyboard, cross-session recovery, dictionary-modal crash,
real original Weasel coexistence, formal installer UI or public release is
claimed by this hosted evidence. All test executables and scripts are excluded
from the production candidate; only evidence (not setup binaries) is uploaded.

A failed initial launcher exit remains a failed CI run. The hosted fixture
records bounded read-only tree/config/build/pipe observations, and only if
safe, runs a separate exact deployer diagnostic. This cannot pass the test
or substitute for successful first-run execution.

The readiness probe reads the authenticated peer PID and readiness reply
through the same bounded, overlapped pipe connection. It avoids opening a
throwaway connection that can occupy the legacy server while disconnecting;
all original peer, live-service, resource-conflict and same-PID checks remain.

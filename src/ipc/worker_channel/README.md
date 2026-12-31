# Native local Worker channel (isolated transport slice)

This module exercises an actual cross-process Windows named pipe. The server
uses a Hagemi-specific local namespace with the current Windows SID, session ID,
and 128 bits of OS-generated randomness. The name is not an authorization
secret. The sole first instance rejects remote clients, has a protected DACL for
the current SID, and is not inheritable. Both endpoints compare the OS-reported
peer PID/session against an already trusted live process handle and verify its
token user SID and session against their own. No message is accepted as an
identity assertion; the application-facing channel is obtained only after these
checks. The authenticated channel retains its own non-inheritable duplicate of the
peer process handle, verifies before I/O and again before yielding an inbound
message. A different same-user program may deny service, not authenticate as the
expected process. The transport is not protection against a compromised trusted
peer duplicating its own handle.

This is the native transport prerequisite for the session-scoped persistent
Worker/broker. The next integration must derive the expected process handles
from a trusted protected product executable/launch capability, distinguish
controller and suggestion roles, bind the protocol to the existing authority
instance/generation and cancel stale requests; a PID received in a request must
never be used for authorization. Production continues to reject live-provider
calls, and the ordinary Worker remains unchanged. Session zero is supported for
isolated hosted testing of the primitive, not authorization to run an interactive
product service in session zero. No product registration, real credentials,
user settings, user input, external network, or desktop changes.

The channel has one owner/thread per instance. Reads and writes use bounded
message mode and overlapped operations with a capped wait. A failed, oversized
incoming, or timed-out I/O closes the connection, never accepts a partial
message. Cancelled I/O is drained before buffer destruction; Windows cancellation
completion itself is not a guaranteed hard wall-clock deadline, so these calls
must not run on host input or UI threads. Client connect fails promptly for an
absent/busy instance; callers may use bounded backoff. Invalid local outgoing
length is refused without writing to an otherwise established channel.

On GitHub-hosted Windows only:
```
python scripts/fetch_provider_json.py --output-dir build/provider-json
cmake -S src/ipc/worker_channel -B build-worker-channel -DHAGEMI_PROVIDER_JSON_INCLUDE=build/provider-json
cmake --build build-worker-channel --config Release
ctest --test-dir build-worker-channel -C Release --output-on-failure --no-tests=error
```

Tests spawn exact copies of the isolated test executable and verify genuine
two-process exchange, DACL/non-inheritance, name and first-instance isolation,
both directions of peer mismatch, malformed frame refusal, idle read/accept
timeout with distinct timeout statuses and bounded elapsed waits and the maximum message size. The same authenticated pipe also holds an actual persistent
`ProviderWorkerSession` inside a child process for multiple commands, driven
by an isolated AppSettingsStore and the real pinned provider wire codec with
synthetic in-memory credentials and offline fixture transport. The test-only
parent is the trusted controller; it exercises OpenAI/Gemini envelope changes,
old-stamp refusal after reload, focus invalidation, explicit disabled and damaged-settings reload statuses and zero
additional synthetic calls on rejected requests. This is not an exposed
production protocol or permission to use a real provider.
The tests do not establish cross-user,
cross-session, protected-image or interactive TSF acceptance.

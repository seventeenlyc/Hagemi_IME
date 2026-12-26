# Isolated settings control process (Phase A)
A persistent test-only process on private stdin/stdout. Explicitly supply an
existing isolated root: `--settings-root <dir>`. It reads only settings.cfg,
and never initializes the production user directory, a network service, or
Windows credentials. `--synthetic-status` enables a real in-memory fixture
record and a deterministic fixture status error for the other provider.
No secret bytes appear in the output, configuration file or process arguments.

Commands (bounded to 128 bytes, numeric sequence strictly increasing per child):

- `SNAPSHOT <seq>`
- `RELOAD <seq>`
- `STATUS <seq> <mock_local|openai_compat|gemini_api>`

Replies: `SETTINGS <seq> <instance> <generation> <ok> <fallback> <error> <hex-encoded settings>`
or `STATUS <seq> <instance> <generation> <provider> <credential-state>`.
Other commands or invalid/repeated sequence return ERR without echoing input.
Every reload advances the instance-local generation, even on parse failure.
The service returns all-off defaults on invalid configuration. No action or
credential mutation is exposed in this phase.

This fixture's "ok" means settings parsed in the control process, not a real
provider enabled or settings delivered to the TSF/suggestion process. The
parent must bind responses to the child instance, validate sequence and
generation, and invalidate UI on restart/disconnect; cancellation of requests
in other processes requires a separate data-path integration. This fixture
alone does not provide global process identity or authorization.

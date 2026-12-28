# Leased incoming generation import and committed offline lifecycle

The protected installation session now supplies a narrow staging operation.
It accepts an independently authenticated, still-held source generation and
an exact valid initial transaction, but never a caller-specified destination.
Before any write, it requires absent or eligible terminal journal, exact
registration and physical inventory, an empty staging/parked slot, and
unchanged second observations. It copies explicit manifest files only into
a newly created protected fixed scratch directory, re-verifies the complete
destination against the independent digest, publishes to the fixed staging
slot without replacement, and re-verifies. Any failed or ambiguous import
retains the owned scratch/staged evidence; no automatic destructive repair.
This staging operation itself does not change the durable journal or register
anything. The existing begin/rollover operation remains the required gate.

Hosted Windows fixture: the fixed audited 85-file preview and independently
derived renamed manifest, a protected source outside the product root, real
native port, actual fresh committed registration, terminal rollover and
uninstall commit, and a subsequent genuinely registered reinstall explicitly reverted.
The real source remains byte-exact; an unrelated synthetic coexistence
directory sentinel remains unchanged. Wrong digest, an existing scratch with preserved sentinel, and repeat import are
rejected, as is import during remove. Isolated fault coverage includes journal drift
after the second observation before writes, partial copy after the first actual
file, and published staging followed by failed observation. Evidence stays
intact and retries are refused. Debug and Release must each run the
exact test. This is **not** a production setup executable, actual original
Weasel coexistence, desktop input, or a different-version upgrade test;
those require the subsequent installer entry and isolated acceptance.

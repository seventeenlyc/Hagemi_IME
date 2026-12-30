# HAGEMI-IME-096: synthetic persisted profile and pack rollback

Experimental hosted integration test only; does not install or integrate a dictionary into the product.
The existing fresh-profile A/B probe and samples are unchanged. The separate probe accepts only
a newly created direct runner-temp fixture with a dedicated prefix and marker and must run from
that fixture, with linked directories and files refused. All data is synthetic.

1. Create missing-only synthetic configurations, fixed Luna pinned data, exact runtime and a new private user directory.
2. Train a non-first candidate of `shijie` from a small fixed permitted set using actual Rime
   candidate selection and commit recognition 30 times. Require it to become Top-1.
3. Start a new process with the same profile and require the learned candidate to remain Top-1.
4. Enable the exact existing experimental pack via an explicit **fixture shared schema** change,
   leaving the user's three custom configuration files untouched. Require actual pack build/load,
   modern control `智能体` Top-1, existing learned and legacy controls Top-1.
5. Restore the original shared schema, redeploy the same user profile with stale pack files left
   inside the fixture and require the previously compiled pack table size and SHA-256 remain unchanged
   before and after rollback, deployed schema pack list empty, no pack load, modern control baseline
   miss, learned and legacy Top-1. At each schema revision wait for a distinct actual filesystem
   timestamp, and inspect the deployed schema through Rime (one exact pack when enabled, zero otherwise).

Use the same 68 pinned native static data files, exact DLL and unchanged main dictionary table.
The profile database must be persistent and nonempty; its bytes can legitimately change when
Rime reads or learns, so no byte-identical database claim is made. Three user custom files are
checked byte-for-byte at each phase. The report includes only synthetic ranks, hashes and
counts, never copies of the database or raw Rime diagnostics. No real user profile is accessed.
CI validates one controlled synthetic learning and rollback scenario, not performance, all
upgrade scenarios, all input behavior or licensing. `production_ready=false`.

# HAGEMI-IME-052 — leased terminal rollover

Explicitly adopt a fresh transaction only after a prior terminal record and
complete observed initial slot layout agree, under the same protected product
lease. Observe the independently trusted new digest pair before and immediately
before atomic record replacement. Verify exact prior record, different nonce,
retained active/registration digest, absent parked slot, expected staged
generation, then durable CAS and exact readback. No filesystem/registry effect
or implicit cleanup is invoked. Ambiguous write or readback always blocks
this tick. The caller must independently authenticate the new digest pair
and ensure a bounded fresh nonce; the disk record is not release authority.

Dedicated hosted fixture exercises real protected file inventories and durable
journal replacement for committed fresh -> upgrade, reverted upgrade -> remove,
committed remove -> fresh and reverted fresh -> fresh. It refuses stale record,
same nonce, wrong and independently mismatched digest with identical physical inventory, partial registration, extra parked slot, modified
retained image, missing or nonempty but changed second observation and replay. Synthetic registration
evidence is explicit. No production entry is introduced; native registry
integration and actual installer execution remain separate work.

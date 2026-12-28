# Hosted administrator-manifest bootstrap

The administrator manifest requests the OS consent for the actual launch
image, not a file reopened by an ordinary application. The bootstrap never
starts a deployer or server with elevated permissions, never accepts paths
or arbitrary arguments, and delegates all install/remove effects to the
same protected transaction implementation. The no-argument UI has
install/remove/cancel. The fixed CLI exists for isolated CI only.
A direct privileged removal must retain the runtime-absence guard under
the same installation lease; never weaken it to pass CI.

After setup completes, ordinary launch is a separate action, never a
child of the elevated installer. Hosted tests must check the actual
bootstrap resource digest, requireAdministrator PE manifest, refusal
with an ordinary token, fixed input and non-elevated service, owned
removal and exact original/product user-data sentinels. CI executes the
fixed command-line actions; it cannot claim real UAC UI interaction
was tested. The hosted-only build is not distributed or run on the
owner's computer. Public release, corresponding-source verification,
full dependency closure and live cloud capability remain separate.

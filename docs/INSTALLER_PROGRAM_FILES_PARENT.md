# Installer's Windows x64 product parent

The real installer must not accept an installation root from environment variables,
command-line arguments or the current directory. `ProgramFilesParent::open()`
requires a native AMD64 process on an AMD64 OS, queries the x64 Program Files
known folder through the Shell API, and holds each canonical, non-reparse
ancestor without delete sharing. It validates the effective parent owner and
DACL before handing the path to the private product-container provisioning
routine.

Program Files is maintained by Windows and may be owned by TrustedInstaller.
The special TrustedInstaller trust applies only to the OS-selected parent.
Inherit-only ACEs do not grant rights on that parent; the separately created
product leaf uses a protected, explicit Administrators/SYSTEM ACL with only
read/execute for ordinary users. Existing product leaves, the stable lock,
journal and generations still pass their independent stricter checks. No
system directory ACL is changed by the implementation. Unknown ACL shapes,
untrusted effective write/delete/ACL rights, unsupported architecture, path
aliases or reparse points fail closed.

`LeasedBackend::open_program_files()` is a path-bound provisioning adapter,
not a shipping installer entry point. It also requires an elevated process token with effective Administrators membership, refuses thread impersonation, and keeps the provisioning helper private. It is not invoked by any production
executable; registration and payload moves must still be independently
authenticated and transactionally integrated. The hosted tests query the
actual Windows folder only read-only and run existing provisioning/lease
tests entirely beneath their temporary isolated directory. No user-machine
build, install or real cloud calls are involved.

# Actual preview generation move (isolated)

This is an independent hosted Windows verification slice, not the
installer or a deployable production release.

The workflow downloads the already reviewed fixed preview from run
52245111765, source base
`e8b582996d39167b86c328e8f36d7f7d804a8f3d4591213961ea2c219cfe8985`.
The independently fixed ZIP SHA-256 is
`6b5176ec93dc1e04f7d82e4cd91de891ff862fec30fc6bfab4e48cab08f9e807`,
and the expected native manifest SHA-256 is
`f817cea97354deefc1c8cd807838e8309626b7ad77ec2101b3044a9631196080`.
The actual audit must retain 11 PE + 68 static data + 6 license = 85 assets.
Its report must explicitly be preview-only with the three completeness /
production flags false. A digest inside the staged directory is never
trusted as the expected digest.

The native test constructs an isolated protected **mirror**, not the
original Python directory. It rejects incorrect manifest size, links,
streams, reparse points and unexpected inventory; holds all expected source handles through both inventory checks, refuses a
source junction and held-directory replacement, and copies only verified
manifest members via CREATE_NEW and flushes; then independently verifies
every mirrored member with the CNG SHA-256 verifier while holding the
exclusive product lease. It uses the existing Windows journal store and
directory move operation to publish the real 85-member generation into
`active`, read it back, reject replay, explicitly roll back to `staged`,
and verify the entire generation again. Wrong expected digest must refuse;
wrong digest and both replays leave exact journal bytes and all slots
unchanged. A one-byte real payload mutation and an unlisted extra file must
also refuse verification; restoring the owned mirror restores verification.
Debug and Release both run the actual isolated test.

Registration is deliberately a synthetic absent observer; no payload
program is executed, no real registry mutation or user files are touched.
Only the uniquely created hosted fixture directory is disposed. No
production installer, corresponding-source closure, terminal cleanup,
desktop installation or runtime usability is certified. The one fixed
artifact is intentionally branch-specific, not a permanent CI dependency.

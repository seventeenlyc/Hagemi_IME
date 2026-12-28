# Hosted installed offline input fixture (draft)
A separate native acceptance runner holds the authenticated installed generation
and its single operation lease. It verifies a newly restricted LUA token is
medium-integrity, not elevated, and has no effective Administrators membership,
then uses that token only for the fixed installed deployer, server and owned
synthetic host. It does not fall back to elevated runtime or change the desktop
DACL. A job object bounds any owned test children. The host checks its own
token and that only its own focused Edit receives the N/I/Space synthetic keys;
the actual text must be produced twice by the installed native TSF path with
AI fixture modes absent. No arbitrary executables or commands are accepted.

This is a disposable hosted verification design, not a production service
launcher; the runner intentionally refuses environments without the required
interactive input focus and verified non-elevated token. Microsoft reference:
CreateRestrictedToken and CreateProcessAsUserW documentation.

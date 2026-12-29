# Product default schema closure

The pinned upstream rime-prelude default at commit
`f84155789a78912f7b7dada7549618a7146345b7` lists quick5, but the
68-member product data inventory does not contain quick5.schema.yaml.
librime reports a deployment failure even when the other schemas compile.
The actual hosted first-run test returned 64 and a separate deployer
returned 1. We keep that error check intact.

The product data stage verifies the original Git blob and removes only
the exact quick5 list entry. Both the input pin and resulting SHA-256 are
fixed in code and the production data inventory. All five remaining
primary schemas must have a corresponding shipped .schema.yaml. The
independent data verifier checks exact output content and schema closure.
The installed file count and recipe license records remain unchanged.
The original upstream fixture is retained under tests/fixtures with
the same pinned rime-prelude source and the recipe license
(see installer/licenses/RIME_RECIPE_LGPL-3.0.txt).

This changes only the shared product default, never a user's existing
custom YAML or original Weasel profile. Real standard-user deployment
and a newly rebuilt same-generation installer candidate must still
pass independently. No public release is implied.

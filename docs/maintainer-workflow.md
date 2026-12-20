# Maintainer workflow

## Planning and public Git

The source repo ignores `.planning/`, `.local/` and `.gsd/`. Keep planning in a
separate checkout at `.planning/`. Project maintainers obtain its private
repository URL privately and can clone it into that directory in a fresh source
checkout. OpenGSD can read and write there with `commit_docs: false`. Save it
independently at useful checkpoints. Its seed includes a local save helper.
Review planning before backing it up. Keep credentials, ROMs, firmware, logs,
inventory and machine-specific records in `.local/` or outside both histories.

Install the public Git guards with `git config --local core.hooksPath .githooks`
from the source checkout. The commit guard checks the index. The push guard
checks the complete history of outgoing refs. The GitHub job checks history
without cloning the planning repo. These checks cover reserved paths including
a forced planning gitlink. Review content and staged diffs for sensitive data
in other locations, and keep local inputs out of release staging. CI can detect
a leak after a push, so run the local guards before sending refs. Avoid sweeping
ignored directories with `git clean -xdf`.

Full development and release checks should run from a public-only checkout
with synthetic or rights-cleared inputs. An owner-local gameplay run is a
separate manual check and can yield a minimized public regression without
publishing the original content or log.

## CI and releases

Pull requests run through one `ci-gate` workflow on Linux. `ci-gate` aggregates
the `diagnostic`, `private-paths` and `package` jobs: a failing constituent makes
it red, and all three green makes it green. Protect `main` by requiring
exactly `ci-gate`; the prior `diagnostic` and `private-paths` contexts are
replaced, not added to. Leave the `Platforms` jobs out, because they do not run
on ordinary pull requests and a required check that never reports blocks the
merge.

The package rehearsal runs on every pull request from `ci.yml` with no path
filter, so a release pull request always packages. `tests/ci-gate.test.py` runs
in the `diagnostic` job and again in `ci-gate`, so a structural regression fails
the same pull request that introduces it.

Set the required check with this command:

    gh api -X PATCH repos/szTheory/geosatchel/branches/main/protection/required_status_checks \
      -H "Accept: application/vnd.github+json" \
      --input - <<'JSON'
    {"strict": false, "contexts": ["ci-gate"]}
    JSON

Read it back with this command:

    gh api repos/szTheory/geosatchel/branches/main/protection/required_status_checks \
      --jq '{strict: .strict, contexts: .contexts}'

The owner may apply the same setting in the GitHub UI: Settings, Branches,
`main` branch protection, require the single status check `ci-gate`, and leave
"Require branches to be up to date before merging" off.

`Platforms` runs the full gate on macOS and the core tests on Windows, weekly
when `main` has changed, on manual dispatch, and on pull requests that edit it
or the release workflow. Pushing a `v0.1.0-preview.*` tag runs `Release`, which creates a
draft prerelease only after Linux, macOS and Windows all pass. Publish the
draft by hand.

The current version is 0.19.0 <!-- x-release-please-version -->, read from
`version.txt`.

## Release policy

Three-part `vX.Y.Z` tags are releases. The existing two-part tags `v0.2`,
`v0.13`, `v0.14`, `v0.15` and `v0.19` are milestone markers, not releases, and
must not be re-created as three-part tags. A two-part tag names a milestone
boundary; only a three-part tag starts a release.

The current `Release` workflow trigger is preview-only: only
`v0.1.0-preview.*` tags start a run, and that run creates a draft prerelease.
The three-part `vX.Y.Z` release train is the Phase 40 deliverable, so a
`vX.Y.Z` tag will not trigger `Release` until Phase 40 lands.

The release-please baseline is `bootstrap-sha`, the `v0.19` milestone commit
(`ab306ff`), so the first changelog starts after it. It is not the commit that
introduced `.release-please-manifest.json`; do not move it forward to that
commit. The first automated release is forced with a `Release-As: 0.20.0`
footer on a commit after that baseline. Do not use `last-release-sha`: it is
never ignored and would pin every future changelog to that point.

Pushing to the public repository and creating the `v0.19` milestone tag are a
maintainer gate: review the tree and the release PR before either leaves the
machine. Run `tools/release-preflight.sh <sha>` before any release. It fetches
`origin`, refuses a shallow checkout, refuses a SHA that is not a local commit
or not contained in `origin/main`, and refuses a local `main` that is ahead of
`origin/main`. It passes only for a pushed SHA contained in `origin/main`, and
the `Release` workflow runs the same script with `$GITHUB_SHA`.

`RELEASE_PLEASE_TOKEN` is the Phase 39 prerequisite: a GitHub App installation
token with Contents, Pull requests and Issues write. Phase 36 falls back to
`github.token`, which requires the repository setting "Allow GitHub Actions to
create and approve pull requests". Enable it under Settings, Actions, General,
Workflow permissions; without it the release PR is never created.

Phase 36 sets `skip-github-release: true`, so merging a release PR creates no
tag and no GitHub release; Phase 40 removes the guard when the release train is
ready. The release PR may stay open until the milestone boundary: the cadence is
milestone-gated, not per-merge, so several merged changes accumulate into one
release.

The `.info` reconciliation is deliberate: release-please bumps `version.txt`,
`.release-please-manifest.json` and the annotated line above. A clean configure
emits the same version into the generated `.info`, and `version-consistency`
proves every copy agrees. Do not hand-edit the generated `.info`.

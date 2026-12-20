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

The current version is 0.20.0 <!-- x-release-please-version -->, read from
`version.txt`.

## Packaging

`tools/package.py` is the only packager. It uses the Python standard library
only and writes one deterministic, version-free archive per platform:
`geosatchel-libretro-linux-x86_64.tar.gz`,
`geosatchel-libretro-macos-arm64.tar.gz` and
`geosatchel-libretro-windows-x86_64.tar.gz`. `install.sh` and `SHA256SUMS` are
the other two release assets, so a release directory holds exactly the three
archives, `install.sh` and `SHA256SUMS`.

Build the libretro core and package the host platform with the `gs-package`
target:

    cmake -S . -B build -DGS_BUILD_LIBRETRO=ON -DGS_PACKAGE_TESTS=ON
    cmake --build build --parallel
    cmake --build build --target gs-package

`GS_PACKAGE_PLATFORM` overrides the resolved platform id, and `GS_PACKAGE_OUT`
overrides the output directory (default `build/package`). Verify a package
directory in package mode and a complete release directory in release mode:

    python3 -I tools/package.py verify --out build/package
    python3 -I tools/package.py verify --out dist --assets release

Every archive is written with sorted member names, `mtime` 0, uid/gid 0, empty
owner names, fixed modes and a gzip header with no timestamp. Packaging the same
commit twice must produce byte-identical archives and an identical outer
`SHA256SUMS`; the `Package` workflow builds each archive twice and compares the
two digest files before uploading. Each archive carries an inner `SHA256SUMS`
for its members, and the output directory carries the outer `SHA256SUMS` for the
archives.

`tools/package.py verify` enforces the asset allowlist: a missing, extra,
renamed or zero-byte asset fails with a diagnostic, and every inner and outer
digest is recomputed. Release mode requires exactly the three archives,
`install.sh` and `SHA256SUMS`; package mode accepts one or more of the known
archives plus `SHA256SUMS`. Phase 38 verifies the per-platform package output in
package mode; Phase 40 and Phase 41 switch to release mode when `install.sh`
lands. `GS_ALLOW_DIRTY_SOURCE=1` is a development escape that packages a dirty
work tree; a release-mode archive that carries `dirty=true` in `SOURCE.txt` is
refused.

### Platform baseline

Linux is built inside an `ubuntu:22.04` container. `GS_GLIBC_MAX` sets the
maximum allowed `GLIBC_` symbol version (2.35 by default), and
`package-linux-glibc` fails when `objdump -T` finds a newer symbol. macOS is
built arm64 only, and the Windows archive uses the static C runtime with no
`VCRUNTIME` or `api-ms-win-crt-*` import. Windows cartridge flash persistence
is unavailable until `save.c` is ported. The archive README and
`docs/release-notes.md` state the same limits for consumers.

| Platform | Constraint | Proving check | Evidence |
|----------|------------|---------------|----------|
| Linux x86_64 | glibc symbols at or below `GS_GLIBC_MAX` (2.35 by default) | `package-linux-glibc` runs `tools/check-glibc.py` against the packaged core | Ubuntu 22.04 container build; owner reading on 2026-12-20: SteamOS host glibc 2.43 and RetroArch Flatpak sandbox glibc 2.42, both at or above the 2.35 target |
| macOS arm64 | arm64 only, with no Intel or universal build | `package-macos-arch` runs `tools/check-macos-arch.py` against the packaged core | `CMAKE_OSX_ARCHITECTURES=arm64` in the `Package` workflow |
| Windows x86_64 | static C runtime, with no `VCRUNTIME` or `api-ms-win-crt-*` import | `package-windows-crt` runs `tools/check-windows-crt.py` against the packaged core | `CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded` in the `Package` workflow |

The Linux owner-confirmation cell records the observed SteamOS and Flatpak
runtime versions and the date the owner read them on the Deck. The owner read
glibc 2.43 on the SteamOS host and glibc 2.42 inside the RetroArch Flatpak
sandbox on 2026-12-20. The lower reading, 2.42, is above the 2.35 target, so
2.35 stays as headroom. Never raise `GS_GLIBC_MAX` above an observed floor; a
lower reading forces a lower baseline and a rebuilt Linux archive.

### Packaging CI

The reusable `Package` workflow (`package.yml`) runs the `linux`, `macos` and
`windows` jobs on native runners, each with a documented 5-minute timeout. Every
job packages twice, compares the two `SHA256SUMS` files, runs its platform
constraint check and uploads the archive with `if-no-files-found: error`.
`release.yml` keeps the `v0.1.0-preview.*` tag path and
`tools/package-preview.sh` until Phase 40 wires the release train to the new
assets.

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

`RELEASE_PLEASE_APP_ID` and `RELEASE_PLEASE_APP_PRIVATE_KEY` are the GitHub App
ID and private key for an App with Contents, Pull requests and Issues write.
Create the App under Settings, Developer settings, GitHub Apps, install it on
this repository only, and store those two repository secrets. `release-please.yml`
and `release-pr-automation.yml` mint an installation token per run with the
pinned `actions/create-github-app-token` action, so no installation token is
stored and no hourly refresh is needed. Both workflows run a preflight step that
fails with a clear message when either secret is unset. There is no fallback to
the workflow token.

Phase 36 sets `skip-github-release: true`, so merging a release PR creates no
tag and no GitHub release; Phase 40 removes the guard when the release train is
ready. The release PR may stay open until the milestone boundary: the cadence is
milestone-gated, not per-merge, so several merged changes accumulate into one
release.

The `.info` reconciliation is deliberate: release-please bumps `version.txt`,
`.release-please-manifest.json` and the annotated line above. A clean configure
emits the same version into the generated `.info`, and `version-consistency`
proves every copy agrees. Do not hand-edit the generated `.info`.

### Release PR automation

`.github/workflows/release-pr-automation.yml` runs when the `CI gate` workflow
completes and when a pull request is `labeled` or marked `ready_for_review`. It
resolves open pull requests for the run's head SHA and keeps only release pull
requests whose head branch starts with `release-please--`. It reads the
`ci-gate` check-run for the exact head SHA and requires `status: completed` and
`conclusion: success`, refusing with the SHA and conclusion when the gate is
missing or not green. It derives `vX.Y.Z` from the title
`chore(main): release X.Y.Z` and skips when the tag already exists. It merges
with `gh pr merge PR_NUMBER --auto --squash --match-head-commit SHA`. A moved
head is refused with the expected and actual SHAs. The merge uses the token
minted by `steps.app-token.outputs.token`, never `GITHUB_TOKEN`, because a
`GITHUB_TOKEN` merge starts no downstream `push: main` workflow. Repository
Settings, General, Pull Requests must have Allow auto-merge enabled.

### GITHUB_TOKEN-only rehearsal

On a scratch branch and a scratch workflow triggered by a push to that branch,
merge a pull request with `GITHUB_TOKEN` and confirm no downstream workflow run
starts, then merge with the token minted from the App and confirm the downstream
run starts. Delete the scratch branch and workflow afterwards. The owner gate
records the observed result below it.

Observed result: release PR #6, created by `GITHUB_TOKEN`, produced three
`action_required` `ci-gate` runs with zero jobs (50575511610, 50575684620,
50577576229), so no downstream check ran. After the App secrets were stored,
run 50653810499 executed the full `ci-gate` on the PR head, and the green run
50656970254 on head `b145add` authorized the merge. Merging PR #6 at
2026-12-20T17:44:09Z with the minted App token started the downstream
`release-please` push run 50658493189 successfully.

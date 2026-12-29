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

The current version is 0.23.1 <!-- x-release-please-version -->, read from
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
archives plus `SHA256SUMS`. The per-platform `Package` jobs verify their own
output in package mode; the `Release publish` train verifies the assembled
directory in release mode before it uploads anything. `GS_ALLOW_DIRTY_SOURCE=1`
is a development escape that packages a dirty work tree; a release-mode archive
that carries `dirty=true` in `SOURCE.txt` is refused.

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
`tools/package-preview.sh` for previews, while the `Release publish` train owns
three-part `vX.Y.Z` releases.

## Release policy

Three-part `vX.Y.Z` tags are releases. The existing two-part tags `v0.2`,
`v0.13`, `v0.14`, `v0.15` and `v0.19` are milestone markers, not releases, and
must not be re-created as three-part tags. A two-part tag names a milestone
boundary; only a three-part tag starts a release.

Three-part `vX.Y.Z` releases are cut by
`.github/workflows/release-publish.yml`, which runs on every push to `main`.
release-please creates a draft release and a real tag at its `sha` output; the
train packages that exact commit, assembles exactly the three archives plus
`install.sh` and `SHA256SUMS`, verifies them in release mode, uploads them by
release ID, re-downloads the draft and re-hashes it, and only then publishes
from the `release` environment. A `vX.Y.Z` tag does not start a workflow run by
itself: release-please creates the tag and the train addresses the release by
ID. The `Release` workflow stays preview-only, because only
`v0.1.0-preview.*` tags start a run, and that run creates a draft prerelease.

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

`skip-github-release` is no longer set: when release-please creates a release,
the draft release and its real tag are created together. The release PR does not
wait for the milestone boundary: `release-pr-automation.yml` merges it as soon
as its exact head SHA has a green `ci-gate`, so the cadence is per-merge, not
milestone-gated, and each green release PR reaches the train.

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

### Release train and publishing

`.github/workflows/release-publish.yml` runs on every push to `main` with the
job order `release-please` → `package` → `assemble` → `publish` → `verify`.
`.github/workflows/release-please.yml` is the reusable release-please step that
the train calls; it has no direct push trigger, so exactly one release-please run
happens per push. The train continues only when release-please reports a created
release (`needs.release-please.outputs.released` is `true`); otherwise the
remaining jobs are skipped.

release-please creates a draft release and a real tag at its `sha` output. The
`package` job checks out that exact commit and packages the three platform
archives, so `SOURCE.txt` names the release commit. The `assemble` job downloads
those archives, adds `install.sh` and `SHA256SUMS`, and verifies the directory in
release mode, so exactly the three archives plus `install.sh` and `SHA256SUMS`
are staged. A missing, extra, renamed or zero-byte asset, or any digest
mismatch, blocks the publish.

The draft is addressed by release ID, not by tag: `gh release upload` resolves
only by tag, so the upload uses the release's own `upload_url` with
`releases/$RELEASE_ID/assets`. The `publish` job declares
`environment: release` with no required reviewers (the maintainer is solo, so
the automated draft validation is the gate and a reviewer rule would only stop
the train against itself). It refuses a release that is not a draft with
`prerelease=false` or that does not carry exactly the five validated assets,
then sets `draft=false` and `prerelease=false`, asserts `releases/latest`
resolves to the tag, and proves immutability with `gh release verify`; when that
check finds no attestation it records `immutable=false` and the verify job's
re-download plus SHA-256 is the stated proof instead.

The `verify` job re-downloads and re-hashes every published asset against the
tested `SHA256SUMS`, loads the packaged Linux core with
`tools/check-package.sh`, and runs the README install line verbatim against
`releases/latest/download/install.sh`. It then writes `docs/releases/<tag>.md`
with the tag, the release commit, the five asset digests and one player-visible
change, refuses the record when it names a private path, pushes it to a
`release-record/<tag>` branch, opens a pull request and enables auto-merge, so
the record lands through the same `ci-gate` as any other change. A direct push
is rejected: branch protection requires `ci-gate` on every push, and a fresh
commit has no CI run. The job summary carries the same record immediately.

### Release environment and immutability

The `release` environment exists with no required reviewers. The maintainer is
solo, a reviewer rule would stop the train against itself, and the gate is the
automated draft validation plus the merge of the release PR.

The environment and the repository setting were applied on 2026-12-20:

    printf '{}' | gh api -X PUT repos/szTheory/geosatchel/environments/release -H "Accept: application/vnd.github+json" --input -
    gh api -X PUT repos/szTheory/geosatchel/immutable-releases

Read both back:

    gh api repos/szTheory/geosatchel/environments/release --jq '{name: .name, rules: [.protection_rules[]?.type]}'
    gh api repos/szTheory/geosatchel/immutable-releases --jq .enabled

The first must return an empty `rules` list and the second must return `true`.
A workflow that references a nonexistent environment creates it unprotected,
which is the intended state here, so the explicit PUT exists only to make the
environment and its empty rule set visible before the first train run. The
post-publish immutability proof is `gh release verify`; when it finds no
attestation, the run records `immutable=false` and the re-download plus SHA-256
comparison is the stated fallback. Never claim immutability that the run did not
prove.

### Release recovery

release-please tags the merge commit of the release PR it finds labelled
`autorelease: pending`, then relabels that PR `autorelease: tagged`, so a later
push does not move the release SHA. Recovery for a bad draft is
`gh release delete <tag> --cleanup-tag`, then land a commit with
`Release-As: <a new version>` so release-please opens a new release PR; the same
tag cannot be re-cut at a different commit. If the draft's `sha` predates
`install.sh`, the `assemble` job refuses with that diagnostic, and the same
delete-then-new-version recovery applies. Never hand-edit `SHA256SUMS` or
re-upload an asset outside the train.

GitHub renames a draft to `untagged-<sha>` when a release update omits
`tag_name`, so every release `PATCH` in the train restates it. This left
`v0.22.0`, `v0.23.0` and `v0.23.1` under placeholder names. A published release
is immutable, so that state is repaired by keeping a verified copy of its
assets, deleting the release (not the version tag) and recreating it with
`gh release create <tag> --verify-tag`.

### One-time bootstrap

PR #6 (`chore(main): release 0.20.0`) was merged at `b325242` while
`skip-github-release` was set, so it kept the `autorelease: pending` label and
no release was created from it. That label was removed from PR #6 on 2026-12-20:

    gh api -X DELETE repos/szTheory/geosatchel/issues/6/labels/autorelease%3A%20pending

The first published release therefore comes from the follow-up release PR that
release-please creates at the Phase 40 head after the Phase 40 PR merges, not
from PR #6.

### Release timeouts

Each new train job uses the rule `max(5, ceil(seconds * 1.5 / 60))`: measure the
job's elapsed seconds on a recorded run, multiply by 1.5, divide by 60, round up,
and keep a 5-minute floor. Each new job starts at a documented floor and is
replaced by the measured budget after the first run, with the run URL cited
beside the value.

Measured in
[run 50674579808](https://github.com/szTheory/geosatchel/actions/runs/50674579808):
`assemble` 21 s, `publish` 8 s, `verify` 13 s to the record step, and the
reusable `release-please` job 12 s. Every one keeps the 5-minute floor, so each
job declares `timeout-minutes: 5` and its comment carries the seconds, the
arithmetic and that run URL. The `verify` figure stops at the record step
because that run failed there, so the steps after it are unmeasured; the comment
says so rather than inventing a number.

### First release evidence

The first published release records the tag, the release URL, the run URL,
whether `gh release verify` succeeded or the fallback was recorded, and the five
asset digests.

Observed result: `v0.20.0` published from
[run 50674579808](https://github.com/szTheory/geosatchel/actions/runs/50674579808)
at commit `754e0ed5b423d762eb7d3303a27cd4dbdd70cb15`, with the release at
[releases/tag/v0.20.0](https://github.com/szTheory/geosatchel/releases/tag/v0.20.0)
reporting `draft=false`, `prerelease=false` and `releases/latest` resolving to
the tag. `gh release verify v0.20.0` succeeded against the immutable-release
attestation, so the immutability proof is the attestation and not the fallback.

| Asset | SHA-256 |
|-------|---------|
| `geosatchel-libretro-linux-x86_64.tar.gz` | `b5b2e89da48a93dd0824b0456689afc87b2ec7386fd28ace9be7e3dab9c1dd7a` |
| `geosatchel-libretro-macos-arm64.tar.gz` | `5f01a69903ae9d4a188c8df402ac775cf0b1bfe99451238c29e2f8d9cfc4ea9a` |
| `geosatchel-libretro-windows-x86_64.tar.gz` | `65ea9f012a713f55ec05990a6c2e136383fa46ab098ae007260801fc0d9d3771` |
| `install.sh` | `894556abb7104af260be144e9dca293fc6063295418653474b9729994f3b645a` |
| `SHA256SUMS` | `8a2df423188d642f99c39b0ad92ca1fa27a7d26635a346ff086f0f3b5e160eab` |

The first run failed after publishing, at the record guard: its drive-letter
alternative matched the `s:/` in a `https://` link, so every record was
refused. The guard is now anchored on a non-alphanumeric character, a
regression test pins both directions, and the record landed in
[PR #9](https://github.com/szTheory/geosatchel/pull/9). The verify job cannot be
re-run for an already-published tag, which is why the record needed its own
commit.

`v0.20.1` then published from
[run 50677503087](https://github.com/szTheory/geosatchel/actions/runs/50677503087)
at commit `91025fb66f6163f8125441608ea3766cf439ab8c`. Its verify job got past
the record write, so the guard fix held, and failed at the direct push: branch
protection requires `ci-gate` on every push and a fresh commit has no CI run, so
GitHub rejected it with `Required status check "ci-gate" is expected`. The
record now goes to a `release-record/<tag>` branch and lands through an
auto-merged pull request, which is the same gate as any other change. The
`v0.20.1` record is committed alongside this note.

### Re-verifying a published release

The `verify` job runs only inside the train, so an already-published tag cannot
be re-verified by re-running that job. This is the REL-01 recovery: repeat the
same checks by hand against the published assets, with every scratch path in a
fresh temporary directory. Run it from the source checkout so
`tools/check-package.sh` builds its own check host.

    TAG=v0.22.0
    work=$(mktemp -d)
    mkdir -p "$work/assets" "$work/home"
    gh release download "$TAG" --dir "$work/assets"
    (cd "$work/assets" && shasum -a 256 -c SHA256SUMS)
    tools/check-package.sh "$work/assets/geosatchel-libretro-macos-arm64.tar.gz"
    HOME="$work/home" sh "$work/assets/install.sh" --version "$TAG"
    HOME="$work/home" GS_LATEST_TAG="$TAG" sh "$work/assets/install.sh" --check

On Linux, check the outer `SHA256SUMS` with `sha256sum -c SHA256SUMS` instead of
`shasum -a 256 -c SHA256SUMS`. Pass the host archive to `tools/check-package.sh`:
the macOS arm64 archive on Apple Silicon, the Linux x86_64 archive on Linux. The
release's own `install.sh` installs the pinned tag into the throwaway `HOME`, so
the maintainer's real install is untouched. `GS_LATEST_TAG` makes `--check`
compare against the tag under test instead of resolving `releases/latest`, which
is what makes the check meaningful for any tag; omit it only when the tag under
test is the current `releases/latest`.

Observed result: on 2026-12-23 the sequence was run against `v0.22.0` on a
macOS arm64 host. `gh release download v0.22.0` fetched the five assets, and
`shasum -a 256 -c SHA256SUMS` reported `OK` for all three archives and for
`install.sh`. `tools/check-package.sh` on
`geosatchel-libretro-macos-arm64.tar.gz` (SHA-256
`4a7c02874eb3c25b9afc18ef5eecb6299eae07784987fd847e3ee6136fc31aec`) printed
`package check: 4 cases passed`. The release's own `install.sh --version v0.22.0`
printed `installing geosatchel v0.22.0 (sha256
4a7c02874eb3c25b9afc18ef5eecb6299eae07784987fd847e3ee6136fc31aec)` and `wrote
install receipt`, and `install.sh --check` printed `geosatchel: up to date
(v0.22.0)` both with and without `GS_LATEST_TAG=v0.22.0`, because `v0.22.0` is
the current `releases/latest`.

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

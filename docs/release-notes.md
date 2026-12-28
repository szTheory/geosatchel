# Release notes

These notes cover the geosatchel libretro packages published for this release.
The archive names are version-free, so `releases/latest/download/<name>` stays
stable across releases.

## What's new in this release

- **A game that waits on timer 2 no longer stalls.** The machine now raises the
  interrupts of timers 2 and 3, so a game that waits for a voice clip to finish
  moves on. Save states from an earlier version do not load; cartridge saves and
  console settings do.

## Platform limits

- **Linux x86_64** — built on Ubuntu 22.04 and requires glibc 2.35 or newer.
- **macOS arm64** — Apple Silicon (arm64) only; there is no Intel or universal
  build.
- **Windows x86_64** — uses the static C runtime, so no Visual C++
  redistributable is required. Windows cartridge flash persistence is
  unavailable until `save.c` is ported.

## Verifying a download

Each archive contains an inner `SHA256SUMS` covering its members. The release
directory contains the outer `SHA256SUMS` covering the archives and
`install.sh`. Verify the downloaded assets with `sha256sum -c SHA256SUMS` from
the directory that holds them.

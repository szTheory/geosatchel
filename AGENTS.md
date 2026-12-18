# geosatchel

geosatchel is a portable-C emulator project for the SNK Neo Geo Pocket and Neo Geo Pocket Color.

- Keep one deterministic machine behind a small native C interface. Put file IO,
  platform policy, and libretro/libfuturo translation at the edges. Use domain
  names and introduce a boundary when it gives a device, host, or test clear
  ownership.
- Prioritize a qualified libfuturo route from the first usable machine slice.
  Keep libretro as the first owner-play route on RetroArch and ES-DE. Record
  exact artifacts and evidence for each host.
- Prefer a small release-ready vertical slice and early user feedback. Cover
  success, failure and boundary behavior. Use deterministic properties,
  meaningful mutation checks and independent references where they reveal bugs.
  Minimize discoveries into ordinary regression tests.
- Keep implementing CPU, devices, boot and host behavior with authored or
  rights-cleared firmware and homebrew when owner media is unavailable.
  Use owner media to qualify the stock route and report that evidence separately.
- Keep owner data, firmware, game files and raw playtest logs in `.local/` or
  outside the checkout. Commit only deliberately publishable, rights-cleared
  materials. Read [maintainer workflow](docs/maintainer-workflow.md) before
  committing or packaging. Never include private source locations in public files.
- Maintainers with planning access should read `.planning/bootstrap/START-HERE.md`
  before OpenGSD kickoff and keep `.planning` in its own ignored Git checkout.
  Public contributors and CI can work from the public tree alone.

Maintainers with private planning access follow the standing milestone workflow
in `.planning/ROLLING-ROADMAP.md` when preparing, completing or handing off a
milestone. Refresh the immediate, near-, mid- and long-term outcomes from
new evidence. Pick the strongest next candidate and use focused read-only
subagents to scope it before requesting a decision. Cover the relevant
technical, owner, verification, operations and preservation perspectives,
then challenge the recommendation for gaps. Prefer primary sources, small
dependency trees and fast checks that surface specific failures early.
Record the recommendation, tradeoffs, acceptance evidence and approval
boundaries in the private planning checkout so autonomous execution starts
with the agreed scope.

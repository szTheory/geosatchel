# Changelog

## [0.23.1](https://github.com/szTheory/geosatchel/compare/v0.23.0...v0.23.1) (2026-12-28)


### Bug Fixes

* raise the timer 2 and 3 interrupts ([726a64a](https://github.com/szTheory/geosatchel/commit/726a64a5ce3d62c2cdda4f990c6507a86782957d))
* raise the timer 2 and 3 interrupts ([b67450b](https://github.com/szTheory/geosatchel/commit/b67450b72ce8a8686cdb37c662926ff82309df44))

## [0.23.0](https://github.com/szTheory/geosatchel/compare/v0.22.0...v0.23.0) (2026-12-24)


### Features

* keep your console settings safe when you quit a game ([e9ddb8e](https://github.com/szTheory/geosatchel/commit/e9ddb8e58b96986487ac96dc5af49b1758777de7))
* keep your console settings safe when you quit a game ([084a6b0](https://github.com/szTheory/geosatchel/commit/084a6b0f24e9da27a8995789ca34814410c0a543))

## [0.22.0](https://github.com/szTheory/geosatchel/compare/v0.21.0...v0.22.0) (2026-12-21)


### Features

* **41:** publish curated release notes in the release body ([#21](https://github.com/szTheory/geosatchel/issues/21)) ([296755c](https://github.com/szTheory/geosatchel/commit/296755c10dee4e7ccca8d4cac3825e5b65625814))

## [0.21.0](https://github.com/szTheory/geosatchel/compare/v0.20.2...v0.21.0) (2026-12-21)


### Features

* **41:** install with a receipt, check state, and roll back ([#15](https://github.com/szTheory/geosatchel/issues/15)) ([0615358](https://github.com/szTheory/geosatchel/commit/0615358ab7c81757678f85f4c2bdc595ae6d5682))

## [0.20.2](https://github.com/szTheory/geosatchel/compare/v0.20.1...v0.20.2) (2026-12-20)


### Bug Fixes

* **40:** land the release record through an auto-merged pull request ([#11](https://github.com/szTheory/geosatchel/issues/11)) ([fa0d4bb](https://github.com/szTheory/geosatchel/commit/fa0d4bb8437d8f8f31c68dc8a963899928bac0b0))

## [0.20.1](https://github.com/szTheory/geosatchel/compare/v0.20.0...v0.20.1) (2026-12-20)


### Bug Fixes

* **40:** stop the record guard from rejecting a URL as a Windows path ([#9](https://github.com/szTheory/geosatchel/issues/9)) ([e46ce76](https://github.com/szTheory/geosatchel/commit/e46ce76989c756024a9b2aa524d7c8989396c65e))

## [0.20.0](https://github.com/szTheory/geosatchel/compare/v0.20.0...v0.20.0) (2026-12-20)


### Features

* **36-02:** carry the authored version into packaging and the SDK identity ([2220453](https://github.com/szTheory/geosatchel/commit/2220453c16c5e8fd688d293de1ef00748f5f1015))
* **36-02:** generate the libretro .info from version.txt ([7ce7beb](https://github.com/szTheory/geosatchel/commit/7ce7beb0362c98ff27a166c0a0e521ac0f0163e5))
* **36-03:** prove the authored, CMake, core and .info versions agree ([70728e1](https://github.com/szTheory/geosatchel/commit/70728e1b06dd5c7a10813158451b045308cb4084))
* **36-03:** reject single-copy version divergence in docs and packaging ([23385dc](https://github.com/szTheory/geosatchel/commit/23385dcbc54abac2c38ff3d378e7489b59542b5b))
* **36-04:** add manifest-mode release-please config and push workflow ([9234466](https://github.com/szTheory/geosatchel/commit/92344668727360c49b406b2cc964d7cfc5812721))
* **36-05:** add the release preflight and its offline failure matrix ([339d896](https://github.com/szTheory/geosatchel/commit/339d89649aa0c3b5f2fe45220b7fa60b05e81bd3))
* **36:** derive the version from version.txt ([566fe52](https://github.com/szTheory/geosatchel/commit/566fe52d79f60fbe9c9647f7f1ad0e15faea39f8))
* **37-01:** add one pull-request CI gate with three reusable constituents ([2d5620c](https://github.com/szTheory/geosatchel/commit/2d5620c236d4a84bd5fa60842c6b61c429650047))
* **37-01:** register the ci-gate test in CTest and the diagnostic job ([8502bf3](https://github.com/szTheory/geosatchel/commit/8502bf335ed7599c505a83aa55158856313b9953))
* **37-02:** record the ci-gate required check and assert the docs ([64a478b](https://github.com/szTheory/geosatchel/commit/64a478bbc7dbd860fdc4d8e87f0f748a107fc3a9))
* **38-01:** add deterministic version-free packager ([591da8f](https://github.com/szTheory/geosatchel/commit/591da8f75d1cee367a9475f3018315b00b3d400b))
* **38-01:** wire gs-package and allowlist CTest into CMake ([52564fa](https://github.com/szTheory/geosatchel/commit/52564faaa000616de38c2e8b7dbdd48be89ccd33))
* **38-02:** add and register the platform constraint checks ([b817f99](https://github.com/szTheory/geosatchel/commit/b817f99a964daab3e720277efed5d1d10dcb0ff8))
* **38-03:** add three-platform packaging workflow and its structural proof ([5704f48](https://github.com/szTheory/geosatchel/commit/5704f48710a2aecfc92348b3513e0052920558c5))
* **38-03:** run the packaging workflow test in CTest and the diagnostic job ([10706ec](https://github.com/szTheory/geosatchel/commit/10706ece7fdb18406f4f0f14fa634db48bb63e58))
* **38-04:** publish the version-free release-notes source ([4345d7f](https://github.com/szTheory/geosatchel/commit/4345d7fe5dea48f5d918b97e594ce6e7b44bcc42))
* **38-04:** record the packaging contract and platform baseline ([f96e99d](https://github.com/szTheory/geosatchel/commit/f96e99d10c3af2098a21fe367ac18d49208c4764))
* **39-01:** merge a release pull request on the exact head SHA's ci-gate ([d52bc82](https://github.com/szTheory/geosatchel/commit/d52bc8232f263474c367ea7d10d100c8ad96fa27))
* **39-02:** mint the release-please App token per run with a fail-fast preflight ([b3d1fb5](https://github.com/szTheory/geosatchel/commit/b3d1fb54fc9932ce9e7586f67ee2ff9874c72b5b))
* **39-03:** record the release App prerequisite, merge policy and rehearsal ([e63ad1d](https://github.com/szTheory/geosatchel/commit/e63ad1dfac04873d16fa0439a77e4d0899877468))
* **40:** publish verified releases from the release train ([#7](https://github.com/szTheory/geosatchel/issues/7)) ([ce5cf74](https://github.com/szTheory/geosatchel/commit/ce5cf74c41575ec040d0c5e38a02dc46dce3d59c))


### Bug Fixes

* **36:** WR-01 document the preview-only Release trigger ([cb4af4a](https://github.com/szTheory/geosatchel/commit/cb4af4ab032823be036bf944112c3096507ad974))
* **36:** WR-02 correct the bootstrap-sha baseline description ([dbacc2c](https://github.com/szTheory/geosatchel/commit/dbacc2cda764a92ec75de4f2e9f41c6ba440731c))
* **36:** WR-03 refuse an unverified source commit or dirty tree ([5a4e27f](https://github.com/szTheory/geosatchel/commit/5a4e27f1c8b86a5306da167cb40a5448ae699586))
* **36:** WR-04 anchor the release-config test on the action step ([8f69a06](https://github.com/szTheory/geosatchel/commit/8f69a062b4f4c0b3c01aee50e040b23d03dbf279))
* **36:** WR-05 prove CMake derives the version from version.txt ([2c84ffb](https://github.com/szTheory/geosatchel/commit/2c84ffb4b78b67bc5b1d740c981a1179007b1454))
* **37:** WR-01 chain the ci-gate success checks and pin them ([ba48319](https://github.com/szTheory/geosatchel/commit/ba48319bfd4d6cceacbfcb1b6217fbef51743759))
* **37:** WR-02 reject paths and paths-ignore on ci.yml ([38025ea](https://github.com/szTheory/geosatchel/commit/38025eae60e0c521e62a326cf94cfd583ac69218))
* **37:** WR-03 assert the structural test is invoked ([5d05bf8](https://github.com/szTheory/geosatchel/commit/5d05bf864fafb1f4c311805901a671082d32bdb4))
* **37:** WR-04 reject pull_request_target in every workflow ([a47b3e5](https://github.com/szTheory/geosatchel/commit/a47b3e5ad69ca2157c9d5027160575a5d95537e4))
* **38:** build the runahead test on POSIX only ([50efec3](https://github.com/szTheory/geosatchel/commit/50efec3fde5b36a75098d10f21a7698cd3bd3d5d))
* **38:** compare the Windows digest files by exact file hash ([5f86cf7](https://github.com/szTheory/geosatchel/commit/5f86cf7aa594f0e07dbf1b623fccb19ada98b0c3))
* **38:** list archive members when a repeat build differs ([ab71dec](https://github.com/szTheory/geosatchel/commit/ab71dec450fca81f480f4954b43477e313994552))
* **38:** mark the container workspace safe for git ([f493754](https://github.com/szTheory/geosatchel/commit/f493754ef6a2c9f3e0e397370e6dc326799ab52d))
* **38:** pin the packager interpreter to the PATH Python ([4e860cb](https://github.com/szTheory/geosatchel/commit/4e860cb350b310dcc9443eb0dac0b9677f1ff308))
* **38:** prove repeat-build determinism with one packager command ([555a382](https://github.com/szTheory/geosatchel/commit/555a3822fb2d13df44c8392dbcdbf8f424042eed))
* **38:** report the first differing archive byte on a repeat build ([6d12b77](https://github.com/szTheory/geosatchel/commit/6d12b774af5e0fe7098a8b89b127fbc413c19c3d))
* **38:** write staged text with LF on every platform ([d79dcd2](https://github.com/szTheory/geosatchel/commit/d79dcd2e52c33adcef55ef09fed7ce7dd4401198))

## [0.20.0](https://github.com/szTheory/geosatchel/compare/v0.19.0...v0.20.0) (2026-12-20)


### Features

* **36-02:** carry the authored version into packaging and the SDK identity ([2220453](https://github.com/szTheory/geosatchel/commit/2220453c16c5e8fd688d293de1ef00748f5f1015))
* **36-02:** generate the libretro .info from version.txt ([7ce7beb](https://github.com/szTheory/geosatchel/commit/7ce7beb0362c98ff27a166c0a0e521ac0f0163e5))
* **36-03:** prove the authored, CMake, core and .info versions agree ([70728e1](https://github.com/szTheory/geosatchel/commit/70728e1b06dd5c7a10813158451b045308cb4084))
* **36-03:** reject single-copy version divergence in docs and packaging ([23385dc](https://github.com/szTheory/geosatchel/commit/23385dcbc54abac2c38ff3d378e7489b59542b5b))
* **36-04:** add manifest-mode release-please config and push workflow ([9234466](https://github.com/szTheory/geosatchel/commit/92344668727360c49b406b2cc964d7cfc5812721))
* **36-05:** add the release preflight and its offline failure matrix ([339d896](https://github.com/szTheory/geosatchel/commit/339d89649aa0c3b5f2fe45220b7fa60b05e81bd3))
* **36:** derive the version from version.txt ([566fe52](https://github.com/szTheory/geosatchel/commit/566fe52d79f60fbe9c9647f7f1ad0e15faea39f8))
* **37-01:** add one pull-request CI gate with three reusable constituents ([2d5620c](https://github.com/szTheory/geosatchel/commit/2d5620c236d4a84bd5fa60842c6b61c429650047))
* **37-01:** register the ci-gate test in CTest and the diagnostic job ([8502bf3](https://github.com/szTheory/geosatchel/commit/8502bf335ed7599c505a83aa55158856313b9953))
* **37-02:** record the ci-gate required check and assert the docs ([64a478b](https://github.com/szTheory/geosatchel/commit/64a478bbc7dbd860fdc4d8e87f0f748a107fc3a9))
* **38-01:** add deterministic version-free packager ([591da8f](https://github.com/szTheory/geosatchel/commit/591da8f75d1cee367a9475f3018315b00b3d400b))
* **38-01:** wire gs-package and allowlist CTest into CMake ([52564fa](https://github.com/szTheory/geosatchel/commit/52564faaa000616de38c2e8b7dbdd48be89ccd33))
* **38-02:** add and register the platform constraint checks ([b817f99](https://github.com/szTheory/geosatchel/commit/b817f99a964daab3e720277efed5d1d10dcb0ff8))
* **38-03:** add three-platform packaging workflow and its structural proof ([5704f48](https://github.com/szTheory/geosatchel/commit/5704f48710a2aecfc92348b3513e0052920558c5))
* **38-03:** run the packaging workflow test in CTest and the diagnostic job ([10706ec](https://github.com/szTheory/geosatchel/commit/10706ece7fdb18406f4f0f14fa634db48bb63e58))
* **38-04:** publish the version-free release-notes source ([4345d7f](https://github.com/szTheory/geosatchel/commit/4345d7fe5dea48f5d918b97e594ce6e7b44bcc42))
* **38-04:** record the packaging contract and platform baseline ([f96e99d](https://github.com/szTheory/geosatchel/commit/f96e99d10c3af2098a21fe367ac18d49208c4764))
* **39-01:** merge a release pull request on the exact head SHA's ci-gate ([d52bc82](https://github.com/szTheory/geosatchel/commit/d52bc8232f263474c367ea7d10d100c8ad96fa27))
* **39-02:** mint the release-please App token per run with a fail-fast preflight ([b3d1fb5](https://github.com/szTheory/geosatchel/commit/b3d1fb54fc9932ce9e7586f67ee2ff9874c72b5b))
* **39-03:** record the release App prerequisite, merge policy and rehearsal ([e63ad1d](https://github.com/szTheory/geosatchel/commit/e63ad1dfac04873d16fa0439a77e4d0899877468))


### Bug Fixes

* **36:** WR-01 document the preview-only Release trigger ([cb4af4a](https://github.com/szTheory/geosatchel/commit/cb4af4ab032823be036bf944112c3096507ad974))
* **36:** WR-02 correct the bootstrap-sha baseline description ([dbacc2c](https://github.com/szTheory/geosatchel/commit/dbacc2cda764a92ec75de4f2e9f41c6ba440731c))
* **36:** WR-03 refuse an unverified source commit or dirty tree ([5a4e27f](https://github.com/szTheory/geosatchel/commit/5a4e27f1c8b86a5306da167cb40a5448ae699586))
* **36:** WR-04 anchor the release-config test on the action step ([8f69a06](https://github.com/szTheory/geosatchel/commit/8f69a062b4f4c0b3c01aee50e040b23d03dbf279))
* **36:** WR-05 prove CMake derives the version from version.txt ([2c84ffb](https://github.com/szTheory/geosatchel/commit/2c84ffb4b78b67bc5b1d740c981a1179007b1454))
* **37:** WR-01 chain the ci-gate success checks and pin them ([ba48319](https://github.com/szTheory/geosatchel/commit/ba48319bfd4d6cceacbfcb1b6217fbef51743759))
* **37:** WR-02 reject paths and paths-ignore on ci.yml ([38025ea](https://github.com/szTheory/geosatchel/commit/38025eae60e0c521e62a326cf94cfd583ac69218))
* **37:** WR-03 assert the structural test is invoked ([5d05bf8](https://github.com/szTheory/geosatchel/commit/5d05bf864fafb1f4c311805901a671082d32bdb4))
* **37:** WR-04 reject pull_request_target in every workflow ([a47b3e5](https://github.com/szTheory/geosatchel/commit/a47b3e5ad69ca2157c9d5027160575a5d95537e4))
* **38:** build the runahead test on POSIX only ([50efec3](https://github.com/szTheory/geosatchel/commit/50efec3fde5b36a75098d10f21a7698cd3bd3d5d))
* **38:** compare the Windows digest files by exact file hash ([5f86cf7](https://github.com/szTheory/geosatchel/commit/5f86cf7aa594f0e07dbf1b623fccb19ada98b0c3))
* **38:** list archive members when a repeat build differs ([ab71dec](https://github.com/szTheory/geosatchel/commit/ab71dec450fca81f480f4954b43477e313994552))
* **38:** mark the container workspace safe for git ([f493754](https://github.com/szTheory/geosatchel/commit/f493754ef6a2c9f3e0e397370e6dc326799ab52d))
* **38:** pin the packager interpreter to the PATH Python ([4e860cb](https://github.com/szTheory/geosatchel/commit/4e860cb350b310dcc9443eb0dac0b9677f1ff308))
* **38:** prove repeat-build determinism with one packager command ([555a382](https://github.com/szTheory/geosatchel/commit/555a3822fb2d13df44c8392dbcdbf8f424042eed))
* **38:** report the first differing archive byte on a repeat build ([6d12b77](https://github.com/szTheory/geosatchel/commit/6d12b774af5e0fe7098a8b89b127fbc413c19c3d))
* **38:** write staged text with LF on every platform ([d79dcd2](https://github.com/szTheory/geosatchel/commit/d79dcd2e52c33adcef55ef09fed7ce7dd4401198))

# RedPrism packaging

Status: current normative repository contract
Last reviewed: 2026-09-21
Owner: `package.ps1`, `Common/Version.h`, `build.ps1` (the version stamp)

## Scope

How a RedPrism build becomes something a user can download and run: the portable ZIP, what it carries, how it is
named and checked, and how it is proven. The [CI publication contract](Build_UnifiedCI.md) owns hosted release
and WinGet promotion. There is no auto-update: RedPrism never contacts a server ([`Core_CrashHandling.md`](../Core/Core_CrashHandling.md),
[`Core_Settings.md`](../Core/Core_Settings.md)).

## Entry point

`.\package.ps1 [-Platform x64|ARM64] [-SkipBuild] [-SkipSmoke] [-OutputDirectory <dir>] [-BuildNumber <n>]`

1. Builds test-disabled `Release -ProductionOnly` for the platform through `build.ps1` (the same preflight: a running `RedPrism.exe` blocks the
   build and is never terminated), unless `-SkipBuild`.
   The exact source, artifacts, profile, frozen build number and disabled test role must match the build receipt.
2. Reads the version from the built executable (`OriginalFilename` `RedPrism.exe`, `ProductName` `RedPrism`,
   file version `major.minor.<build>.0` from [`Build_Toolchain.md`](Build_Toolchain.md), where `<build>` is the Git commit
   count of `HEAD`). The package version is `major.minor.build`; `Common/Version.h` stays authoritative and the
   script never edits it.
3. Stages `RedPrism-<version>-<Platform>\` under `.build\packages\stage\`, zips it to
   `.build\packages\RedPrism-<version>-<Platform>.zip` (the folder is the ZIP's root) and writes
   `<zip>.sha256` (`<hash> *<name>`, the `sha256sum` form winget's `InstallerSha256` can take).
4. Runs the clean-extraction smoke.

`.build\` is never committed; packages live there only.

## Staging rules

| Staged | Rule |
| --- | --- |
| `RedPrism.exe` | The Release executable only; test executables and PDBs never ship |
| Dependency DLLs | The executable's import table, walked transitively with `dumpbin /dependents`: a name found next to the executable (vcpkg's app-local copies: `yyjson.dll`, `zip.dll`, `z.dll`) or in the Visual C++ redistributable CRT folder is staged and walked in turn; every other import is Windows' own. Without `dumpbin` every DLL next to the executable and the standard CRT set are staged instead |
| Visual C++ CRT | App-local from the installed Visual Studio's `VC\Redist\MSVC\<version>\<platform>\Microsoft.VC*.CRT` (`vcruntime140*.dll`, `msvcp140*.dll` as imported). Release links `/MD`; the Debug CRT is not redistributable, so a package is always Release. The Universal CRT ships with Windows 10 and later and is not staged |
| `ThirdPartyNotices\<port>.txt` | vcpkg's `share/<port>/copyright` for `yyjson`, `libzip`, `zlib`, `clipper2` and `wil` |
| `ThirdPartyNotices\redmonitor.txt` | `ThirdParty/RedMonitor/LICENSE.txt`, the RedMonitor client's notice at the locked commit |
| `ThirdPartyNotices\inherited-code.txt` | `ThirdParty/Notices/InheritedCode.txt`, the MIT notice of the code RedPrism was ported from |
| `ThirdPartyNotices\lucide.txt` | `ThirdParty/Lucide/LICENSE` (ISC, plus the MIT notice for the Feather-derived icons) |
| `ThirdPartyNotices\clipper2-fork.txt` | The exact license beside the in-tree Clipper2 fork in `Common/BoundedClipper/LICENSE` |
| `ThirdPartyNotices\\dxui.txt` | The MIT license from the pinned DxUi source checkout. |
| `ThirdPartyNotices\\dxui-*.txt` | The pinned source's WIL, KaTeX, libfyaml, bundled xxHash, toml++, Unicode and WHATWG notices. `dxui-components.md` links to the colocated license files and supplies exact-source links for provenance. SDK builds stage the verified SDK notice bundle in `ThirdPartyNotices\\DxUiSdk`. Packaging verifies the staged DxUi notice paths and byte hashes in the final ZIP for either recipe. |
| `README.md`, `usage.md` | `docs/README.md` and `docs/usage.md` as shipped |
| `SettingsStore.schema.json` | The canonical settings authoring schema, shared by both profile names |
| `LICENSE.txt` | The project's MIT license; third-party notices retain their own licenses |
| `THIRD-PARTY-NOTICES.md` | The list of every component the package compiles in or ships, with links to the staged license files |
| `vcpkg.json`, `Dependencies\{DxUi,Lucide,RedMonitor}.lock.json` | The exact manifest and dependency locks referenced by the package notice index |
| `Lang\RedPrism-<tag>.dll` | Releases with translated resource modules stage them in this shared layout. v1 contains the embedded English table. [Chrome strings](../UI/UI_ApplicationChrome.md#strings) |

Nothing else: no settings template (the app writes it), no crash folder, no registry work.
Packaging verifies the byte hashes of the staged notice material and resolves every relative Markdown link
in the notice index and nested notice catalogs against the finished ZIP.

## Clean-extraction smoke

The ZIP is expanded into a fresh folder and the extracted executable runs with a `Path` reduced to
`%SystemRoot%\System32`, `%SystemRoot%` and `System32\Wbem`, so a DLL the package forgot cannot be found on the
developer's machine, with an isolated `LOCALAPPDATA` directory verified to stay untouched. Production `--help`
lists `--capture` / `--screenshot` and omits every test-only switch (`--self-test`, `--crash-probe*`,
`--bench`, `--demo`, `--dpi`, `--isa`). Every gated switch (`--self-test --warp`, `--crash-probe <dir>`,
`--crash-probe-worker`, `--crash-probe-dxui`, `--bench kernels-smoke`, `--demo transform`, `--dpi 96`,
`--isa scalar`) must refuse with exit `2` before creating crash folders, windows, or user data. Both
`--capture <owned-path> --warp` and its `--screenshot` alias must create a nonempty hidden native capture with
embedded resources.

### Documented Production Release exceptions

- `--capture <png>` and its `--screenshot <png>` alias: clean-extraction hidden WARP smoke verifying embedded
  resources and rendering without opening user settings or profile directories; zero steady-state CPU/memory
  impact on ordinary launches.
- `--redmonitor-probe`: sibling `RedMonitor` consumer contract probe executed before application startup; zero
  steady-state CPU/memory impact on ordinary launches.
The packaged settings schema must match its source SHA-256. The executable must carry the packaged file version.
Its `--version` command must exit within 30 seconds and report the same version. Smoke evidence is retained. The full in-product regression suite belongs to
the preceding test-enabled Release role; see [unified CI](Build_UnifiedCI.md). The smoke is skipped with a notice when the host cannot run the platform (ARM64 packaged on x64) or
with `-SkipSmoke`.

The hosted production adapter requests a fresh version 1 smoke result under `.build/logs/package-smoke/`.
The package writer records the execution outcome against the admitted source, architecture, run attempt and
pre-extraction ZIP SHA-256. Only the exact recorded ZIP from a passed execution enters the production receipt.

## What the user gets

Extract the folder anywhere and run `RedPrism.exe`. "Portable" means no installer and no registry: settings and
crash reports still live under `%LocalAppData%\RedPrism` per user, never next to the executable
([`Core_Settings.md`](../Core/Core_Settings.md)). The executable is unsigned in v1, so SmartScreen may ask once on
first run; the `.sha256` beside the download is the integrity check.

## Follow-ons (not v1)

- **Code signing**: a certificate and `signtool` on `RedPrism.exe` before zipping; the script gains one step.
- **MSIX or an installer**: only if file associations for `.prism` or Start-menu integration are wanted.
- **Auto-update** (the legacy Sparkle): out of v1 by decision; a later update check would be opt-in and documented
  before it exists.

## Validation

`package.ps1 -Platform x64` exits 0 with the smoke passed; `package.ps1 -Platform ARM64` exits 0 (smoke skipped on
an x64 host). Recorded at each release and in the C15 closeout with the ZIP names and sizes. It is a release gate,
not part of `test.ps1`.

RedMonitor is installed independently. Application packages include its client MIT notice and no viewer executable, runtime, satellite or theme payload. Normal builds verify only the pinned local header/license; see [RedMonitor integration](../Core/Core_RedMonitorIntegration.md).

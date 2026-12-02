# RedPrism ecosystem audit remediation evidence

## Qualified source

- Product main `dc58b6f9183ebb5b942a6c2bd8b4a4e203e2c0d7` has the same tree as candidate `45f7bea0abeeae286415d06978e5abc8c5da50c5`. Its first audit merge was `c6561978634a9d8d0bc240c40d52d7833e8649b6`. [Product PR](https://github.com/RedSalamanders/RedPrism/pull/137) · [Cancellation fixture PR](https://github.com/RedSalamanders/RedPrism/pull/138) · [Save fixture PR](https://github.com/RedSalamanders/RedPrism/pull/139)
- DxUi API 4 remains pinned to `f2e328a0a26a18ca66bf4b2aea77bf010c9515e1`. The CI engine is `deca88d3d3d23e564ae468fabcc10af5fca98ae7`. The admitted native-input digest was `f51926af9f4c04790ada59f207dca26b8d3eb23e15ccaa93d744277dcab3c5bf`.
- Hosted native Release `0.1.924`, run `46986301066` attempt `1`, executed the Full product scopes on each native architecture, including the real clipboard IO, the hidden WARP runtime suite and the Release assertion probe. Both lanes cleared the common test gate. Both production roles used tested extraction of their native ZIP and bound the executed smoke to that archive and attempt. The job receipts were checked against the admitted source and attempt. Each ZIP was hashed against its receipt. [Hosted qualification](https://github.com/RedSalamanders/RedPrism/actions/runs/46986301066)

| Platform | Native regression | Expected skips | Production ZIP SHA-256 |
| --- | ---: | ---: | --- |
| x64 | 7 suites | 0 | `1e9e76869e9625b6e8e03d2b88f09077744619fd7b8c352c347b7f27e04e0d93` |
| ARM64 | 7 suites | 0 | `7694e09b76c27591d512aff4fcf1f55f395d976bd9f698a1944b658de03067f4` |

Both canonical scope reports list the seven executed suites as Captures, Composition, Document, Host, IO, Performance and Runtime. Both Release assertion probes passed. The WARP body returned 0 after 92,219 ms on x64 and 109,141 ms on ARM64. Each trace observed application shutdown, lifetime exit and COM uninitialization. These durations are observations of the isolated hosted runs.

## Local matrix and focused validation

The original product candidate and both fixture-correction candidates each returned `FULL_PASSED` in the local PrePush matrix. Six Debug, Release and ASan Debug builds produced zero warnings and errors. The three x64 profiles ran their applicable non-clipboard tests. The three ARM64 profiles compiled. The hosted run supplied both native IO and Runtime lanes. The toolchain also compiled the production-only ARM64 profile locally with zero diagnostics before the final test correction. The focused x64 Debug cancellation replay executed both variants in hidden WARP windows and observed native cloak, restoration and resumed presentation. The older local production ZIP exercised both capture options and test-mode refusal, with SHA-256 `d041c929f4ea638f39db45bc7dd8c4dbcb5f180956165643919762ad5a951d51`. The table above records the packages on qualified main.

| Findings | Verified behavior |
| --- | --- |
| RP-01, RP-07 | Existing exploded project replacement needed the accepted folder version, and a new destination used create-only publication. Save rollback used an exclusively owned directory and preserved an unrelated `.old` directory. Guarded rename tests exercised unsupported fallback and refusal while preserving the original. |
| RP-02 | Device recovery stopped after three attempts under persistent injected loss. Device generation change retired stale display state. The rendering fixture observed cloak and restore with frame-latency waiting and checked the separate synthetic presentation bypass. |
| RP-04 | Failed migration kept the loaded legacy values and the original file. A later save re-observed the canonical destination and could complete without replacing a concurrent external edit. |
| RP-05, RP-11 | The posted Busy notice resolved its resource argument. Duplicate end-session handling, schema fixtures and the documented screenshot/capture entry points were covered. Native production extraction exercised both capture flags and the refusal of test entry points. |
| RP-06 | The archive tooling ran 18 NTFS cases and 14 ReFS cases, with four expected inapplicable ReFS cases. Both checked bytes, ownership and receipts. Owned RedPrism application fixture paths are inventoried in the test contracts. |
| RP-08, RP-09, RP-10 | Early crash reporting handled path and startup failures under the documented fault-writer policy. Startup and worker tests retained the expected crash and allocation behavior. Language fixtures checked the canonical limit, accepted resource location and resource-only loading. |

## WARP retirement and preserved failures

The historical native ARM64 WARP job reached its 5,400-second observation limit while waiting for child PID 8528. Its original job log has SHA-256 `552812f8fd0c82816b5b64ebea8d26899db25aef017d7fb9f25181821c6c24de`. The observed timeout supplied no child stack. The exact historical stop phase remains unknown. The new synthetic held-child probe exercised original-identity diagnostics, a thread-bearing minidump, bounded stream drain and observed owned-child exit before clipboard lease release. [Historical ARM64 job](https://github.com/RedSalamanders/RedPrism/actions/runs/42959845076/job/130323663870)

The initial audit merge passed both native builds and IO, then failed the WARP adjustment cancellation fixture on both runners with exit 5 after `CoUninitialize`. The first variant had already created the shared project target. The second variant lacked the accepted existing version and received the guarded Save refusal. The correction allocated separate create-only destinations and retained the cancellation and pixel assertions. [Initial audit qualification](https://github.com/RedSalamanders/RedPrism/actions/runs/46949250439)

The next native run passed color cancellation and failed the held-state assertion in Save case 14 on each architecture. Both runs reported the expected version conflict with the original folder still present. The fixture now expects its existing object to remain present during the refusal. The shutdown fixtures open their seeded ZIP or folder before issuing ordinary Save so each test reaches its selected stage with an accepted version. The focused hidden x64 Debug diagnostic passed all 15 Save cases, 16 Export cases and 56 file shutdown cases. Its stdout SHA-256 was `c093a5958d4dbf1ea6c948a7672ba7ed05dbbbda1871ad98fcf73610550d5eee`. The diagnostic dispatch was removed before the final candidate validation. [Second qualification](https://github.com/RedSalamanders/RedPrism/actions/runs/46967637611) · [Save fixture correction](https://github.com/RedSalamanders/RedPrism/pull/139)

The isolated native runners supplied clipboard coverage for the qualified source. The P1 pause, Q1–Q15 deliberations and API 6 pin have their own acceptance records. [P1](../../Specs/Plans/WIP/UiNeverBlocks_2026-09-22.md) · [Merge review](../../Specs/Plans/WIP/MergeReview_2026-10-28.md)

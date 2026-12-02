# RedPrism ecosystem audit remediation

**DONE · 3 December 2026 · planned 1 December 2026 at `8a2a234e`**

The admitted `58ed8c6d` x64 and native ARM64 Release regression and production jobs passed. Recheck the affected paths on the exact candidate before execution. Start with **RP-01** because unrelated project data may be removed. Keep the existing Q1–Q15 merge-review decisions and the P1 pause with their owners. Use the existing plan or issue when an audit slice touches their accepted scope. [Merge review](../WIP/MergeReview_2026-10-28.md) · [P1](../WIP/UiNeverBlocks_2026-09-22.md) · [Release run](https://github.com/RedSalamanders/RedPrism/actions/runs/46263299891)

## 1. Project and settings preservation

### RP-01 Bind folder Save As and prove rollback ownership

- [x] Carry the accepted `ProjectFolderVersion` for any existing exploded destination from Save As admission through the save ticket. An absent destination has a separate create-only decision. If the current UI cannot establish an accepted version, refuse replacement before staging. Keep ZIP and folder target shape and identity separate.
- [x] In `SaveExploded`, allocate an exclusive owned rollback location before rotating the accepted destination. Restore or retire a directory only when its identity and ownership match this transaction or a separately recognized recovery record. An arbitrary `<destination>.old` cannot be used for restore or removed on successful publish. Record a discoverable retained location after incomplete cleanup. Reset all target kind and accepted version fields together when creating or closing a document.
- Verify Save As to a distinct existing project, a change after the accepted version, a racing new folder, successful and injected failed publication with an unrelated `.old` sibling, restore of the true rotated project, and partial cleanup. Assert original and competitor trees, published target shape, and exact restart recovery. [Save ticket](../../../RedPrism/ApplicationProjectSaveJobs.cpp#L365) · [Exploded store](../../../Common/ProjectStore.cpp#L2019) · [Project format](../../IO/IO_ProjectFormat.md)

### RP-04 Recover settings persistence after failed migration

- [x] Preserve the legacy file and return a typed outcome when migration fails and the canonical settings cannot be reloaded. Keep loaded in-memory settings available, surface deferred persistence, and safely re-observe an absent or newly written canonical destination before retrying. Avoid an absent accepted target becoming a session-long silent no-op.
- [x] Align the Windows profile leaf comparison and use the owning sibling path helper for recovery names. Check watcher rearm and progress under repeated changes. Test clean import, invalid first candidate, concurrent canonical creation, failed initial write, later successful save, and preservation of an externally edited canonical file. [Migration](../../../Common/SettingsStore.cpp#L588) · [App save](../../../RedPrism/ApplicationSettings.cpp#L237) · [Settings contract](../../Core/Core_Settings.md)

### RP-07 Distinguish unsupported rename from refusal

- [x] Restrict the classic fallback in `GuardedFileCommit` to an unsupported variant or other explicitly documented and tested provider result. Preserve cause and destination ownership when a read-only or ACL-protected file refuses replacement.
- Test POSIX success, unsupported variant, genuine access denial and a racing writer, with original bytes and cleanup checked for both fallback paths. [Guarded commit](../../../Common/GuardedFileCommit.cpp#L131)

## 2. Device recovery and native test completion

### RP-02 Bound persistent recovery and retire stale display generations

- [x] Distinguish successful device rebuild, ordinary frame supersession, and a failed frame instead of treating every `S_FALSE` as healthy progress. Bound rapid persistent rebuilds, keep the budget across an immediate retry, and reset it on the defined healthy rendering outcome. Use fallback according to the renderer contract.
- [x] Retire or rebind acknowledged display state when the device generation changes. While a new graph is pending, preserve an explicit pending outcome and avoid a spurious canvas error for the obsolete graph. Continue reporting unexpected `E_ABORT` and real rendering failures.
- [x] Measure occluded chrome activity with native frame-latency waiting in place. Pause or coalesce work only after identifying the effective visibility source. Scope WinEvent callbacks to the windows needed for those transitions. Test a successful rebuild, repeated injected loss, stale display republish, real error, occlusion and restoration. [Frame retry](../../../RedPrism/Application.cpp#L522) · [Display generation](../../../RedPrism/CommittedDisplayController.cpp#L1079) · [Rendering contract](../../Rendering/Rendering_Composition.md)

### RP-03 Resolve the WARP exit bound without releasing a live clipboard user

- [x] Preserve the ARM64 failure log and capture an owned child stack on timeout. Record whether the wait is in application retirement, COM rundown, DLL/static teardown, or another stage before changing DxUi or COM. Reproduce the exact API 4 pin and compare only against a reviewed candidate pin.
- [x] Separate test verdict, redirection drain, and actual owned child lifetime. The unbounded `WaitForExit()` in `finally` deliberately holds shared clipboard admission. Close that gap using the documented child retirement or isolation policy so a live child cannot continue using the clipboard after the lease is released. Explicitly document any change to how the owned timed-out child is settled.
- Verify a held child, terminal clipboard acknowledgment failure, ordinary successful exit, and a subsequent contender requiring the same lease. Preserve the failed run and its PID or process identity. [Runner](../../../test.ps1#L325) · [Clipboard lease](../../Testing/Testing_Validation.md) · [COM shutdown](../../../RedPrism/Main.cpp#L468)

### RP-06 Make archive fixtures filesystem-aware

- [x] Acquire the test directory through the owning tooling route. Test hardlink reuse where the archive policy permits it and independent verified copies on ReFS. Assert bytes, metadata, source preservation, and receipt behavior in both paths. Inventory native `GetTempPathW` callers separately and move fixtures that bypass the documented sandbox.
- Verify the explicit fixture-root route on NTFS and ReFS using existing permitted roots. Keep archived evidence and tool outputs attached to their case. [Archive fixture](../../../Tests/BuildProcessTests/QualificationArchiveTests.ps1#L5) · [Archive storage policy](../../../Build/QualificationArchive.cs#L228) · [Qualification archives](../../Build/Build_QualificationArchives.md)

## 3. UI, crash capture, and product surface

### RP-05 Format Busy and distinguish shipped harness surfaces

- [x] Either format Busy with the intended operation argument or use a localized no-argument resource. Exercise the posted notice that currently displays `{0}…`. Keep the existing `_endSessionPending` guard and verify repeat shutdown query while a prompt is pending.
- [x] Audit benchmark translation units and the ordinary Release help independently. Gate test-only code with the existing profile policy where it is genuinely test-only. Preserve intended user benchmark options and update the clean-extraction help assertion together with the production CLI contract. [Notice formatter](../../../RedPrism/ApplicationFiles.cpp#L251) · [Shutdown guard](../../../RedPrism/ApplicationFiles.cpp#L866) · [Packaging](../../Build/Build_Packaging.md)

### RP-08 Make early crash configuration safe

- [x] Validate crash-directory length and supported path form before a secure CRT copy can enter invalid-parameter handling. Keep early failure records in the owning crash store when available. Resolve which absolute, long, UNC or redirected paths the crash contract supports, and normalize or refuse before fault-time directory creation.
- Verify overlong or unsupported input, valid long path at the supported boundary, and successful main and worker probes. [Crash installation](../../../Common/CrashDumps.cpp#L436) · [Crash contract](../../Core/Core_CrashHandling.md)

### RP-09 Qualify satellite resource path and name handling

- [x] Use the authoritative language-name limit in both settings and loading. Constrain resource loading to the accepted satellite location and resource-only mode, with an explicit reparse policy. Evaluate exclusive datafile loading against supported updates and fallback behavior.
- Verify canonical and legacy satellite placement, valid longer locale name, unavailable or rejected satellite with default resources, and clean-extraction localization. [Localization loader](../../../Common/Localization.cpp#L119) · [Packaging contract](../../Build/Build_Packaging.md)

### RP-10 Verify actual crash capture gaps before changing process teardown

- [x] Map which startup and worker paths execute before crash reporting is installed. Exercise standard Windows exception handling and existing deliberate failure paths. Add earlier ownership or a wrapper only to cover a demonstrated gap. Preserve `EXCEPTION_EXECUTE_HANDLER` process semantics and avoid duplicate capture or premature termination while the crash writer owns a report.
- [x] Audit BrushStroke and Adjust allocation handling against the host policy. Preserve legitimate bounded conditional failures and route unexpected OOM through the configured allocation outcome. Verify startup/worker capture and scoped allocation probes. [Main entry](../../../RedPrism/Main.cpp#L587) · [Crash filter](../../../Common/CrashDumps.cpp#L109) · [Windows exception filter](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)

### RP-11 Ship the canonical settings schema and reconcile CLI docs

- [x] Derive `Specs/SettingsStore.schema.json` from the normative current reader, optional fields, version bounds, defaults and preserved extension values. Wire it to the documented editor or tooling consumer and validate active and legacy fixtures. Keep startup migration and JSON5 authored settings compatible.
- [x] Trace `--screenshot` and `--capture` through the actual parser and package probes, then make the usage, windowing and packaging documentation agree. `IO` and `Runtime` already exist and retain their real clipboard admission. [Suite selection](../../../test.ps1#L96) · [Settings contract](../../Core/Core_Settings.md) · [Usage](../../../docs/usage.md)

## Delivery and closeout

The remediation merged in [PR #137](https://github.com/RedSalamanders/RedPrism/pull/137), with fixture corrections in [PR #138](https://github.com/RedSalamanders/RedPrism/pull/138) and [PR #139](https://github.com/RedSalamanders/RedPrism/pull/139). Exact main `dc58b6f9183ebb5b942a6c2bd8b4a4e203e2c0d7` passed native x64 and ARM64 Release regression, including each hosted clipboard and WARP suite, then both native ZIP smoke lanes. The [reviewed evidence](../../../Measurements/EcosystemAuditRemediation_2026-12-02/README.md) records the first audit failure, the correction and the historical ARM64 timeout disposition. [Hosted run](https://github.com/RedSalamanders/RedPrism/actions/runs/46986301066)

The historical timeout has no original child stack. The current runner captures an owned child on timeout and holds clipboard admission until it observes that child exit. P1, the merge review and API 6 remain governed by their own records.

- [x] Under **CI-03**, attach an executed smoke receipt to the exact ZIP and architecture and exercise skip/refusal behavior. Remove the duplicate Qualification branch when editing the adapter. Adopt the CI-01/02 producer pin through its reviewed receiving change and retain compiler-free CI-04 scope.
- [x] Keep deterministic Io, rendering, settings and tooling checks with source-bound receipts. Run the required native and interactive scenarios for the exact release, preserving P1 and API 6 receiving obligations. Merge durable requirements to the listed specs, then update the WIP and Done indexes. [Run evidence](../../Testing/Testing_RunEvidence.md) · [Unified CI](../../Build/Build_UnifiedCI.md)

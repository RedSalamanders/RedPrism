# Unified organization CI contract

Common sections are identical in every RedSalamanders repository; only the Project adapter carries this repository's facts.

## Ownership and engine pin

This specification owns the project's CI routing. The versioned implementation and policy tests live in
[RedSalamanders/.github](https://github.com/RedSalamanders/.github). The exact reviewed full commit is recorded in
.ci/project.json and every reusable workflow caller. Update those pins together through a reviewed PR. Older references
to automatic native PR matrices or nightly native runs are superseded by this contract.

## Inputs and classification

.ci/project.json declares exclusions and runtime exceptions. Prose, plans, historical measurements and Changes fragments
normally do not require a native build. Shipped schemas, test fixtures, runtime examples, generated build inputs,
resources, dependencies and tooling remain meaningful, including runtime files with .md suffix. Do not exclude all of
Specs or docs without retaining their product/runtime exceptions.

The pinned shared conformance rejects extension-wide Markdown exclusions. Pin maintenance migrates only the original
global default to owned prose locations and known guides. Runtime/test include exceptions retain precedence; historical
artifacts keep their original source identity.

## Pull request checks

PRs run changed-source clang-format feedback and the reviewed compiler-free static subset. Formatting drift fails and
retains a patch. The explicit Commit PR formatting action accepts an open same-repository PR, checks its current head,
commits only selected formatted source paths by ordinary fast-forward push and explicitly dispatches fresh compiler-free
checks for that exact head. Forks retain a patch for their author. PR checks never count as native acceptance.
Compiler-dependent tooling runs in main qualification.

## Main admission and qualification state

After main has remained unchanged for five continuous minutes, its cheap coordinator submits one native admission.
Cumulative native identity uses the complete committed Git input tree, file modes, dependencies, project adapter and
exact engine/policy pins. It is not a truncated files API response or last-merge-only diff. A code merge followed by
prose still requires qualification. Excluded-only edits retain the previous actual success, failure, cancellation or
pending status. Failed unchanged inputs require an explicit fresh retry. Unknown paths are meaningful; unreadable inputs
fail closed. Renames inspect both paths and deletions count. There is no maximum-deferral override while merges
continue.

## Native qualification

The native workflow has a separate repository-plus-platform concurrency group that never cancels running jobs; it uses
GitHub's bounded `queue: max`, which is not an unlimited queue or a promise that jobs can never be cancelled by the
service. New pushes may cancel only obsolete cheap coordinators. A stale queued automatic candidate exits before
provisioning a compiler. Each admitted pipeline freezes one commit, input digest, engine and version. Both native x64
and native ARM64 execute:

1. Release with test targets/hooks enabled; matching source/dependency/toolchain/build evidence is retained.
2. Actual normal regression execution through the canonical test harness and an always-on Release failure probe.
3. A global AND gate verifies both architectures before either production Release job may begin.
4. Separate production-only Release outputs, clean-extraction native smoke and ZIP artifact retention.

These are separate test and production roles. They intentionally compile production code twice; neither a PR matrix nor
a second push matrix repeats the same role. Test receipts and production artifacts never share mutable cached object
outputs. Exact dependency binary cache keys include the engine, native architecture, manifests, locks, restore/toolchain
scripts, props/targets and adapter closure and remain the preferred lookup; a fallback may supply older package archives
within the same runner OS, host architecture and target platform. Cache reuse cannot waive a test gate.

Receipts bind repository, exact source/input identity, workflow run, architecture, role, count unit, positive
discovery/execution, active failure probe and artifact digests. Canonical per-case evidence remains authoritative where
the harness provides it; suite counts are explicitly suite counts, not invented native case counts.
Missing/zero/filtered execution, an unexpected skip, timeout, disabled failure checks or an identity mismatch cannot
qualify production. A focused pass is not Full repository or release qualification.

## Manual and extended qualification

Debug, ASan, paired benchmarks, repeated stress, and other extended obligations run through explicit manual
qualification. Their canonical warnings, native-host rules, budgets, evidence preservation and desktop leases remain
unchanged. There are no scheduled native builds.

## Dependency inputs

The pinned shared engine restores vcpkg's ABI-indexed package cache for normal and manual native qualification. Exact
engine/input keys are preferred; fallback lookup stays within the same runner OS, host architecture and target platform,
and the pinned vcpkg restore still selects each package by its computed ABI. A miss rebuilds the package. This supplies
dependency inputs only: product objects, SDK outputs and build/test receipts are not restored by this cache. Dependency
pins, native execution, failure detectors and production/publication gates remain required. The owning behavior is the
shared engine's Specs/CI.md.

## Evidence upload

Qualification uploads retain adapter evidence separately from workspace logs. Never mix an external sandbox root with
workspace paths in one artifact input; the Windows drive-root common ancestor can become drive-relative. This preserves
diagnostics after failure without moving test data or bypassing native acceptance.

## Publication

Publication is an explicit trusted-main action, defaulting to prepare-only. Select an original successful qualify.yml
run with complete matching receipts and retained ZIPs for both native architectures. Publication promotes those exact
bytes without building, restamping, signing afterwards or substituting an older green run for a later failure.
Missing/expired artifacts require a fresh explicit qualification. Existing conflicting tags, assets or winget
submissions are retained for review and never overwritten. Product releases publish ZIP assets only. Only the five
application products have hosted publication and winget support; the SDK producer, DxUi, keeps its SDK ZIPs as internal
artifacts and has no publication workflow. winget requires anonymous immutable release URLs, matching ZIP hashes, the
configured nested executable, an explicit product license and a working publication credential. Private visibility or
unavailable credentials are readiness gates, never permission to change visibility, billing, licensing or access.

## Security and dependency monitoring

Scheduled dependency, security and status automation remains enabled; CodeQL uses explicit C/C++ build mode none, which
does not invoke a native compiler. Compiler-free CodeQL does not analyze generated code as completely as a build-based
scan:
[GitHub build-mode contract](https://docs.github.com/en/code-security/how-tos/find-and-fix-code-vulnerabilities/manage-your-configuration/codeql-for-compiled-languages).

The organization's shared engine runs a weekly and explicit manual metadata observer across all six default branches. It
inventories the coordinated engine SHA, vcpkg baseline/tool/floors/overrides and custom dependency locks, and reports
available producer updates as advisories. It never restores or compiles native dependencies, edits pins or treats an
upstream main commit as qualified. Missing/private or undeployed repositories remain explicit incomplete coverage.
Built-in dependency review and security alerts retain their supported scopes; custom lock inventory is not a
native/transitive vulnerability scan. See the common
[dependency status contract](https://github.com/RedSalamanders/.github/blob/main/Specs/CI.md).

## Optional isolated native shadow execution

The generated manual `integration-execution.yml` caller runs one frozen candidate under a unique branch pointing at
trusted current main. Trusted operator admission checks exact candidate/controller/caller identity before requesting
read-only native x64/ARM64 test execution. It retains original attempt-bound inputs, receipts, profile bytes and
diagnostics. Shadow execution supplies no required merge check, local coverage delegation, production/package
authorization or main-result adoption. Those gates remain with the current contracts until their separate implementation
and hosted enforcement are qualified. Use the exact pinned shared engine's `Specs/Integration_Candidates.md` and
`Tools/Start-CandidateShadow.ps1`; no caller may run candidate code in a main cache/writer context or cancel another
execution.

## Emergency PR merge

An organization owner may explicitly bypass PR merge checks during a recorded emergency through the GitHub PR override
or gh pr merge --admin --match-head-commit FULL_SHA. Record the reason, blocked checks, exact reviewed head, rollback
and follow-up in the PR and merge commit. The default-branch ruleset uses OrganizationAdmin with pull_request bypass;
automation receives no bypass permission and direct/force pushes stay protected. Failed checks remain their actual
results, and normal main qualification still runs. Production ZIP/SDK and publication requirements remain unchanged.

Follow the common
[emergency merge runbook](https://github.com/RedSalamanders/.github/blob/main/Specs/EmergencyMerge.md), including the
reason file and exact-head CLI procedure. No emergency merge is an ordinary fallback after a failed merge attempt.

## Local commands

The engine implements some product commands once, and a product runs them from its pinned `.ci-engine` through a shim
that keeps the command's name and parameters, as the engine's
[ProjectCommands.md](https://github.com/RedSalamanders/.github/blob/main/Specs/ProjectCommands.md) specifies. A product
adopts a command by copying the template from its pinned engine, in one pull request that replaces its copy. The five
changelog shims are `Tools/Test-Changelog.ps1`, `Tools/Fold-Changelog.ps1`, `Tools/Submit-ChangelogFold.ps1`,
`Tools/Release-Changelog.ps1` and `Tools/Test-ChangelogWorkflow.ps1`. `Test-Changelog.ps1` is read-only and runs while
editing, with `-Base origin/main` in PrePush, and with `-Base` in the static phase of the compiler-free PR checks; main
pushes run no separate changelog comparison. `Fold-Changelog.ps1` folds fragments on the default branch after merge, and
`Submit-ChangelogFold.ps1` performs that fold in a temporary worktree and opens its pull request; hosted workflows never
fold. `Release-Changelog.ps1` is a separate release-only change after every fragment is folded on the base.
`Test-ChangelogWorkflow.ps1` runs the changelog fixtures in engine CI and in each product's tooling tests through its
shim.

## Hosted acceptance

Implementation closeout does not qualify a product. Actual hosted acceptance remains source-bound and is tracked
separately in the organization hosted-acceptance plan. Source changes, tests written, static checks, and the shared
engine's own behavior tests alone do not establish that all six native product pipelines passed.

## Project adapter

### Manifest and entrypoint

None.

### Workflows

Native jobs share one repository/platform lane without cancelling an active run. Queued isolated candidates repeat
source/base/engine/ref and exact-head readiness checks before setup/cache restore. The optional trusted-main manual
native reporter independently verifies original receipts, profile and evidence bytes before an owned exact-head check;
its checks-write token never reaches candidate code. The report is not required yet. Automatic invalidation, strict
stale-base enforcement, hosted reporter acceptance, local delegation and main adoption retain separate open gates.

### Static phase

The Static phase calls root `validate.ps1 -CompilerFree` with the same engine, base and architecture.
Run `validate.ps1` for the complete local independent tooling validation.

### Test build and regression

The adapter retains Full normal regression, hidden WARP smoke, normal bounded performance/capture coverage and
independent native tooling. Long/repeated studies remain manual. The Release canary calls the same always-on Expect used
by HostTests.

The shared adapter requests the documented 5,400-second hidden self-test observation bound on native ARM64, matching the
dedicated native ARM64 helper. x64 keeps the 1,200-second default. This applies to normal Release regression and
explicit qualification; all suites, failure propagation, the assertion probe and matching successful receipts remain
mandatory. Routing controls execute byte-identical adapter copies with isolated engine stand-ins and fixture-contained
job outputs; they establish argument/error handling only, never hosted execution or native acceptance.

### Production and packaging

ProductionOnly excludes standalone Tests projects and preserves the production x64 ISA gate; compiler ISA control
fixtures stay in the test role. package.ps1 -SkipBuild retains runtime/import closure and native clean-extraction smoke.

RedPrism production sets RedPrismEnableTests=false, excludes embedded test translation units, benchmark translation
units, self-tests, TestGates, fault-injection hooks, hot-path test counters, and standalone test projects, and
refuses `--self-test`, `--crash-probe*`, `--bench`, `--demo`, `--dpi`, and `--isa` with exit `2` before startup
(`--capture`, `--screenshot`, and `--redmonitor-probe` stay as documented zero-overhead exceptions). Ordinary local
and CI test builds keep the complete existing tests enabled. Build receipts bind that role; ZIP smoke checks
`--help` omission, all 8 exit-`2` refusals against an isolated `LOCALAPPDATA`, plus real hidden WARP startup captures.

### Publication

The [shared Project release action](https://github.com/RedSalamanders/.github/blob/main/Specs/ProjectRelease.md)
reads the version base from [`Common/Version.h`](../../Common/Version.h). The picker selects a branch
and version before the action merges the version PR and qualifies that branch. Choose **Release** or
**Release + WinGet** to publish the qualified ZIPs.

winget publication uses this product's own explicitly configured MIT license.

Native WinGet qualification runs the installed `redprism --help` and `redprism --version` commands
through the real alias on x64 and ARM64. The version command exits before starting the editor.

Application publication uses WINGET_TOKEN. The owner's 2026-10-31 policy selects the current public organization
repositories except DxUi for organization WINGET_TOKEN access; all six repositories are public, and private applications
remain excluded until their separate public transition. Repository-level secrets override the organization secret and
may be removed only with explicit owner authorization; no repository override exists. The explicitly dispatched
trusted-main RedSalamander promote-publication-credential.yml action retains its historical filename but now performs
manual read-only verification: authenticate the effective token with GET /user and inspect its declared classic
public_repo or repo scope. It never exposes account/token data, writes a secret, checks out code or publishes. Missing
permissions or failed native eligibility remain open acceptance gates.

### Dependencies and SDK role

Admitted matching-native main Release test and production builds may prepare an explicitly distributed SDK at the
unchanged DxUi lock. They pass the same independent descriptor to build and package. Preparation supplies dependency
inputs only; static, local default, Debug/ASan, analysis and manual qualification retain source builds. Exact
toolchain/profile mismatches fall back to source; malformed data refuses. Both native regression and production/package
gates remain. Qualified v2 readers compare actual tool/header/library bytes, selected MSBuild and per-project/per-file
ABI settings. Controlled-origin local runs do not prove live hosted authentication or hosted SDK-hit acceptance.

The deployed engine admits only the three reviewed QualifiedAbiV2 producer attempts with successful x64 and ARM64
qualification. Eligible Release roles authenticate the original run/attempt, caller/controller, archive digest and
independent ABI reference before reuse. An SDK hit supplies dependency inputs; all product regression, detector,
production and extraction gates still run. Record actual recipe selection on each architecture: Source fallback does not
establish live SDK-hit acceptance. Local Debug/ASan remain Source.

### Manual diagnostics

None.

### Dated decisions

**Explicit x64 production continuation (2026-11-02).**

The manually dispatched `.github/workflows/native-arm64-feasibility.yml`, with operation `X64ProductionContinuation`,
uses the existing native Windows x64 runner and the exact clean qualified source
`4895cae73c325ff43adf71735fb9ccd1dd194d22`. It verifies both native regression receipts from run `41404048861` through
the unchanged pinned Regression verifier before building. A new production descriptor retains the identical
source/native digest, build number, version and engine, with the actual continuation run id. The old descriptor and
receipts remain unchanged. Production uses the canonical test-disabled build, package smoke and receipt verifier.
Explicit provenance binds the two runs. The pinned qualified commit must be an ancestor of current `main`; the checkout
and production descriptor remain bound to that exact qualified commit. A later main commit is not implicitly qualified
by this workflow. ARM64 production is deferred at the user's request. This continuation does not update automatic
`ci-state`, authorize publication, or claim complete two-platform production qualification. The existing extended
qualification workflow and automatic main CI remain available with their original behavior. The default
`ARM64Feasibility` option preserves the existing ARM64 branch/configuration guard; selecting the x64 continuation
excludes that ARM64 job. Both operations retain the reviewed manual-only routing owner.

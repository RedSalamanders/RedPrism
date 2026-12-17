<#!
.SYNOPSIS
Runs affected RedPrism tests or an explicitly selected native profile.
.DESCRIPTION
Ordinary calls use Test-Changes.ps1 for affected scopes. Full runs the complete direct profile, and Suites selects explicit scopes.
.PARAMETER Full
Run every applicable scope in the selected profile.
.PARAMETER ParallelSuites
Maximum suite concurrency. RedPrism runs suites serially to preserve the existing desktop and harness ownership.
.PARAMETER LocalSdkBuildReceipt
Original local SDK build record. Requires local native Release, SkipBuild and explicit Runtime/Captures scopes.
.PARAMETER LocalSdkBuildSha256
Independently retained SHA-256 of the original build record. Local results cannot qualify the repository or production.
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'ASan Debug')]
    [string] $Configuration = 'Debug',

    [ValidateSet('x64', 'ARM64')]
    [string] $Platform = 'x64',

    [switch] $Rebuild,
    [string[]] $Suites=@('Host','Document','IO','Composition','Runtime','Stress','Performance','Captures','Tooling'),
    [switch] $Full,
    [switch] $SkipBuild,
    [switch] $SkipTooling,
    [ValidateRange(1, 8)]
    [int] $ParallelSuites = 1,
    [ValidateRange(0, 65535)]
    [int] $BuildNumber = 0,

    [ValidateRange(0, 256)]
    [int] $MaxCpuCount = 0,

    # A deadlock/failure bound, never a performance target. Extended bounds require native ARM64.
    [ValidateRange(1200, 5400)]
    [int] $SelfTestTimeoutSeconds = 1200,
    [string] $LocalSdkBuildReceipt = '',
    [string] $LocalSdkBuildSha256 = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSCommandPath
$affectedOptions = @('Platform','Configuration','SkipBuild','ParallelSuites','Full')
if (-not $Full -and @($PSBoundParameters.Keys | Where-Object { $_ -notin $affectedOptions }).Count -eq 0) {
    Import-Module (Join-Path $repoRoot 'Build/ScopedTesting.psm1') -Scope Local
    $manifest = Read-ScopedTestManifest -Root $repoRoot -SkipProjectRules
    $problem = Get-ScopedComparisonProblem -Root $repoRoot -BaseRef ('origin/' + $manifest.defaultBranch)
    if (-not $problem) {
        $global:LASTEXITCODE = 0
        & (Join-Path $repoRoot 'Test-Changes.ps1') -Mode Affected -Platform $Platform -Configuration $Configuration `
            -SkipBuild:$SkipBuild -ParallelSuites $ParallelSuites
        exit $LASTEXITCODE
    }
    Write-Host "Running the full profile because affected selection is unavailable. $problem" -ForegroundColor Yellow
}

$localSdkMode = [bool]($LocalSdkBuildReceipt -or $LocalSdkBuildSha256)
if ($localSdkMode -and (-not $IsWindows -or $env:GITHUB_ACTIONS -ceq 'true' -or $env:CI_NATIVE_BUILDS_DISABLED -ceq 'true')) {
    throw 'Local SDK runtime requires local Windows native execution.'
}
if ($localSdkMode -and (-not $LocalSdkBuildReceipt -or $LocalSdkBuildSha256 -cnotmatch '^[a-f0-9]{64}$' -or
    $Configuration -cne 'Release' -or -not $SkipBuild -or $Full -or $Rebuild -or
    -not @($Suites).Count -or
    @($Suites | Where-Object { $_ -cnotin @('Runtime','Captures') }).Count)) {
    throw 'Local SDK runtime requires the original build record/digest, Release, SkipBuild and explicit Runtime/Captures only.'
}
$runtimeInput=$null
$runtimeFailure=$null
$iterationLease=$null
try {
if ($localSdkMode) {
    Import-Module (Join-Path $repoRoot 'Build/VisualStudioDiscovery.psm1')
    Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.LocalSdkRuntime.psm1')
    $runtimeInput = Open-CiLocalSdkApplicationRuntimeInput -ProjectRoot $repoRoot -BuildReceipt $LocalSdkBuildReceipt `
        -ExpectedBuildSha256 $LocalSdkBuildSha256 -MSBuildPath (Find-RedPrismMSBuild)
    $sdkVersion=[Diagnostics.FileVersionInfo]::GetVersionInfo($runtimeInput.Build.executable)
    if ($runtimeInput.Build.platform -cne $Platform -or ($BuildNumber -and $BuildNumber -ne $sdkVersion.FileBuildPart)) {
        throw 'Local SDK runtime profile/build number differs from the held native build.'
    }
}
Import-Module (Join-Path $repoRoot 'Build/ScopedTesting.psm1') -Force
if (-not $localSdkMode) {
    $iterationLease = Enter-ScopedProfileLease -Root $repoRoot -Platform $Platform -Configuration $Configuration
}
try {
$scopedManifest = $null
if (-not $localSdkMode) {
    $scopedReports = Get-ScopedReportRoot -Root $repoRoot -Platform $Platform -Configuration $Configuration
    Remove-ScopedIteration -Path (Join-Path $scopedReports 'iteration.json') -Root $repoRoot
    $scopedManifest = Read-ScopedTestManifest -Root $repoRoot -SkipProjectRules
}
$available=@('Host','Document','IO','Composition','Runtime','Stress','Performance','Captures','Tooling')
if($Full){$Suites=$available}
$Suites=@($Suites|ForEach-Object{$_ -split ','}|ForEach-Object{$_.Trim()}|Where-Object{$_}|Sort-Object -Unique)
foreach($suite in $Suites){if($suite -notin $available){throw "Unknown suite '$suite'."}}
if($SkipTooling){$Suites=@($Suites|Where-Object{$_ -ne 'Tooling'})}
if($Configuration -ne 'ASan Debug'){$Suites=@($Suites|Where-Object{$_ -ne 'Stress'})}
if (-not $localSdkMode) {
    Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.Policy.psm1')
    # Direct runs also invalidate scoped results. The lease covers both the invalidation and the native run.
    foreach ($scope in $scopedManifest.scopes | Where-Object { $_.native -and $_.name -in $Suites }) {
        $receipt = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $scopedReports ($scope.name + '.json'))
        if ([IO.File]::Exists($receipt)) { [IO.File]::Delete($receipt) }
    }
}
$nativeArchitecture = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()
if ($Platform -eq 'ARM64' -and $nativeArchitecture -ne 'Arm64') {
    throw 'ARM64 runtime qualification requires a native ARM64 host; use build.ps1 for cross-compilation.'
}

if ($SelfTestTimeoutSeconds -ne 1200 -and ($Platform -ne 'ARM64' -or $nativeArchitecture -ne 'Arm64')) {
    throw 'An extended self-test failure bound requires native ARM64.'
}

if('Tooling' -in $Suites){
    & (Join-Path $repoRoot 'validate.ps1')
    if($LASTEXITCODE -ne 0){throw 'Independent validation failed.'}
}
if(-not @($Suites|Where-Object{$_ -ne 'Tooling'}).Count){Write-Host 'Independent tooling passed; native coverage NOT_EVALUATED';exit 0}
# Fragment and heading validation only. Pending fragments are normal (they are folded on the default branch after merge),
# and the -Base comparison belongs to PrePush and CI: this script may run in a checkout without origin/main.
& (Join-Path $repoRoot 'Tools/Test-Changelog.ps1')
$buildArguments = @{
    Configuration = $Configuration
    Platform = $Platform
    MaxCpuCount = $MaxCpuCount
    EnableTests = $true
}
if($BuildNumber -gt 0){$buildArguments.BuildNumber=$BuildNumber}
if ($Rebuild) {
    $buildArguments.Rebuild = $true
}

if(-not $SkipBuild){
& (Join-Path $repoRoot 'build.ps1') @buildArguments
if ($LASTEXITCODE -ne 0) {
    throw "Build entrypoint failed with exit code $LASTEXITCODE."
}

}

Import-Module (Join-Path $repoRoot 'Build/TestRunEvidence.psm1') -Force
Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.DesktopLease.psm1')
if ($ParallelSuites -gt 1) { Write-Verbose 'RedPrism executes native suites serially.' }
$suiteSkips = @{}
foreach ($scope in $Suites) { $suiteSkips[$scope] = [Collections.Generic.List[string]]::new() }
$instrumented = $null -ne $scopedManifest -and @(Get-ScopedInstrumentation -Manifest $scopedManifest).Count -gt 0
$evidence = Start-TestRunEvidence -Repository $repoRoot -LocalSdkCandidate:$localSdkMode -Context @{ project='RedPrism'; platform=$Platform; configuration=$Configuration; suites=$Suites; selfTestTimeoutSeconds=$SelfTestTimeoutSeconds; localSdkCandidate=$localSdkMode }
$runPassed = $false
$runFailure = $null
$nativeFixture = $null
$previousTemp = $env:TEMP
$previousTmp = $env:TMP
$previousPerfRoot = $env:REDPRISM_PERF_ROOT
try {
if ($Suites -contains 'IO' -or $Suites -contains 'Runtime' -or $Suites -contains 'Host' -or $Suites -contains 'Performance') {
    Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.Policy.psm1')
    if ($env:GITHUB_ACTIONS -ceq 'true' -and [IO.Directory]::Exists($env:RUNNER_TEMP)) {
        $fixtureParent = $env:RUNNER_TEMP
    }
    else {
        $fixtureParent = if ($env:REDPRISM_PERF_ROOT) { $env:REDPRISM_PERF_ROOT } else { [IO.Path]::Combine(($env:SystemDrive + [IO.Path]::DirectorySeparatorChar), 'RedPrism.Perf') }
        if ($fixtureParent -inotmatch '^[A-Z]:\\RedPrism[.]Perf$' -or
            [IO.DriveInfo]::new([IO.Path]::GetPathRoot($fixtureParent)).DriveType -ne [IO.DriveType]::Fixed) {
            throw 'Native fixtures require an existing marked local RedPrism.Perf root.'
        }
        $marker = Assert-CiContainedPath -Root $fixtureParent -Path (Join-Path $fixtureParent '.redprism-perf-owner')
        $markerBytes = [Convert]::ToHexString([Text.Encoding]::ASCII.GetBytes('RedPrism performance root owner v1' + [char]10))
        if (-not [IO.File]::Exists($marker) -or [Convert]::ToHexString([IO.File]::ReadAllBytes($marker)) -cne $markerBytes) {
            throw "Native fixtures require an existing marked RedPrism.Perf root. Checked $fixtureParent."
        }
        $env:REDPRISM_PERF_ROOT = $fixtureParent
    }
    $nativeFixture = Assert-CiContainedPath -Root $fixtureParent -Path (Join-Path $fixtureParent ('rpt-' + [guid]::NewGuid().ToString('N').Substring(0,12)))
    if (Test-Path -LiteralPath $nativeFixture) { throw 'Native fixture directory collision.' }
    $null = [IO.Directory]::CreateDirectory($nativeFixture)
    $env:TEMP = $nativeFixture
    $env:TMP = $nativeFixture
    Write-Host "Native fixtures: $nativeFixture"
}
$outputRoot = if ($localSdkMode) { $runtimeInput.Build.runtimeRoot } else { Join-Path $repoRoot ".build\$Platform\$Configuration" }
$executable = Join-Path $outputRoot 'RedPrism.exe'
$hostTests = Join-Path $outputRoot 'HostTests.exe'

$info = [Diagnostics.FileVersionInfo]::GetVersionInfo($executable)
if ($info.OriginalFilename -ne 'RedPrism.exe' -or $info.ProductName -ne 'RedPrism') {
    throw 'RedPrism.exe is missing its Windows version identity.'
}

Import-Module (Join-Path $repoRoot 'Build/ScopedTesting.psm1') -Force
$buildAttestation=Join-Path $outputRoot 'build-attestation.json'
if (-not $localSdkMode) {
    $attestationKey = Get-ScopedBuildAttestationKey -Root $repoRoot -Platform $Platform -Configuration $Configuration -BuildNumber $info.FileBuildPart
    if (-not (Test-ScopedReceipt -Path $buildAttestation -Identity $attestationKey)) {
        throw 'Native test artifact/source/profile/toolchain attestation is stale or missing. Run build.ps1 -EnableTests before -SkipBuild.'
    }
}
# First, so that every later run is known to end on a failed runtime check instead of opening a dialog on the desktop.
if (-not $localSdkMode) {
# Local app-only scopes contain none of the standalone executables this probe owns.
Write-Host 'Running failure report self-tests...' -ForegroundColor Cyan
& (Join-Path $repoRoot 'Tests\BuildProcessTests\FailureReportTests.ps1') -OutputRoot $outputRoot -Configuration $Configuration -Suites @($Suites | Where-Object {$_ -in @('Host','Document','IO','Composition')} | ForEach-Object {if($_ -eq 'IO'){'IoTests'}else{$_+'Tests'}}) -EvidenceRun $evidence
if ($LASTEXITCODE -ne 0) {
    throw "Failure report self-tests failed with exit code $LASTEXITCODE."
}
}

foreach ($suite in @(
        @{ Name = 'HostTests'; Scope = 'Host'; Path = $hostTests; Label = 'host contract'; RequiresInteractiveDesktop = $false },
        @{ Name = 'DocumentTests'; Scope = 'Document'; Path = (Join-Path $outputRoot 'DocumentTests.exe'); Label = 'document model'; RequiresInteractiveDesktop = $false },
        @{ Name = 'CompositionTests'; Scope = 'Composition'; Path = (Join-Path $outputRoot 'CompositionTests.exe'); Label = 'composition'; RequiresInteractiveDesktop = $false },
        @{ Name = 'IoTests'; Scope = 'IO'; Path = (Join-Path $outputRoot 'IoTests.exe'); Label = 'project I/O'; RequiresInteractiveDesktop = $true }
    )) {
    if($suite.Scope -notin $Suites){continue}
    Write-Host "Running $($suite.Label) tests..." -ForegroundColor Cyan
    # IO owns real clipboard fixtures; the other console suites use private state.
    $suiteLog = Join-Path $evidence.Path ($suite.Name + '.log')
    Invoke-CiInteractiveDesktopOperation -RequiresInteractiveDesktop $suite.RequiresInteractiveDesktop -Operation {
        & $suite.Path 2>&1 | Tee-Object -FilePath $suiteLog
        if ($LASTEXITCODE -ne 0) {
            throw "$($suite.Name).exe failed with exit code $LASTEXITCODE."
        }
    }
    foreach ($skip in (Select-String -LiteralPath $suiteLog -Pattern '^SKIP\s+')) {
        $suiteSkips[$suite.Scope].Add($skip.Line)
    }
}

if ($Configuration -eq 'ASan Debug' -and 'Stress' -in $Suites) {
    Write-Host 'Running concurrent raster stress...' -ForegroundColor Cyan
    & (Join-Path $outputRoot 'DocumentTests.exe') --stress 2>&1 | Tee-Object -FilePath (Join-Path $evidence.Path 'DocumentTests.stress.log')
    if ($LASTEXITCODE -ne 0) {
        throw "DocumentTests.exe --stress failed with exit code $LASTEXITCODE."
    }
    Write-Host 'Running concurrent worker stress...' -ForegroundColor Cyan
    & $hostTests --stress 2>&1 | Tee-Object -FilePath (Join-Path $evidence.Path 'HostTests.stress.log')
    if ($LASTEXITCODE -ne 0) {
        throw "HostTests.exe --stress failed with exit code $LASTEXITCODE."
    }
    $probeLog = Join-Path $evidence.Path "ASan-probe-$Platform-$([guid]::NewGuid().ToString('N')).log"
    New-Item -ItemType Directory -Path (Split-Path $probeLog) -Force | Out-Null
    $previousOptions = $env:ASAN_OPTIONS
    try {
        $env:ASAN_OPTIONS = 'halt_on_error=1:abort_on_error=0:detect_leaks=0'
        & $hostTests --asan-probe *> $probeLog
        $probeExit = $LASTEXITCODE
    } finally {
        $env:ASAN_OPTIONS = $previousOptions
    }
    if ($probeExit -eq 0 -or -not (Select-String -LiteralPath $probeLog -SimpleMatch 'AddressSanitizer: heap-use-after-free' -ErrorAction SilentlyContinue)) {
        throw "ASAN failed to diagnose the isolated deliberate defect: $probeLog"
    }
    Write-Host "PASS AddressSanitizer detection probe: $probeLog"
    # The probe executable must exit non-zero. Clear LASTEXITCODE so later PowerShell
    # steps (Start-Process, provenance scripts) do not inherit that native failure.
    $global:LASTEXITCODE = 0
}

if('Runtime' -in $Suites){
Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.Policy.psm1')
$probeFolder = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $repoRoot '.build/crash-probe-artifacts')
foreach ($probeKind in @('main', 'worker', 'dxui')) {
    Write-Host "Running $probeKind crash probe..." -ForegroundColor Cyan
    $crashRoot = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $probeFolder ($probeKind + '-' + [guid]::NewGuid().ToString('N')))
    [void][IO.Directory]::CreateDirectory($crashRoot)
    $crashErr = Join-Path $evidence.Path "RedPrism.crash-probe-$probeKind.err.log"
    $probeArguments = @('--crash-probe', ('"' + $crashRoot + '"'))
    if ($probeKind -eq 'worker') { $probeArguments += '--crash-probe-worker' }
    if ($probeKind -eq 'dxui') { $probeArguments += '--crash-probe-dxui' }
    $probe = Start-Process -WindowStyle Hidden -FilePath $executable -ArgumentList $probeArguments -PassThru `
        -RedirectStandardError $crashErr
    # Keep the process handle open until exit observation. Windows PowerShell can otherwise return an empty
    # ExitCode after a bounded WaitForExit; an unobserved terminal result must never qualify a gate.
    $null = $probe.Handle
    if (-not $probe.WaitForExit(30000)) {
        throw "The $probeKind crash probe timed out (PID $($probe.Id)); it was not terminated."
    }
    $probe.WaitForExit()
    $dumps = @(Get-ChildItem -LiteralPath $crashRoot -Filter 'RedPrism-report-*.dmp' -File -ErrorAction SilentlyContinue)
    $pendingMarker = Join-Path $crashRoot 'pending.txt'
    $pendingText = if (Test-Path -LiteralPath $pendingMarker) { (Get-Content -LiteralPath $pendingMarker -Raw).Trim() } else { '' }
    if ($null -eq $probe.ExitCode -or $probe.ExitCode -eq 0 -or $dumps.Count -ne 1 -or $dumps[0].Length -lt 4 -or $pendingText -ne $dumps[0].FullName) {
        throw "The $probeKind crash probe did not leave one dump and marker in $crashRoot (exit $($probe.ExitCode), $($dumps.Count) dumps, marker '$pendingText')."
    }
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($dumps[0].FullName))
    try {
        if ($reader.ReadUInt32() -ne 0x504D444D) { throw "The $probeKind crash probe did not write an MDMP header." }
        if ($probeKind -eq 'dxui') {
            # MINIDUMP_HEADER and MINIDUMP_DIRECTORY use the same fixed-width fields on both platforms.
            $null = $reader.ReadUInt32() # Version
            $streamCount = $reader.ReadUInt32()
            $directoryRva = $reader.ReadUInt32()
            $exceptionRva = 0
            $reader.BaseStream.Position = $directoryRva
            for ($stream = 0; $stream -lt $streamCount; ++$stream) {
                $type = $reader.ReadUInt32()
                $size = $reader.ReadUInt32()
                $rva = $reader.ReadUInt32()
                if ($type -eq 6 -and $size -ge 16) { # ExceptionStream
                    $exceptionRva = $rva
                    break
                }
            }
            $faultThread = [regex]::Match([IO.File]::ReadAllText($crashErr), 'DxUi crash probe fault_thread=(\d+)')
            if (-not $exceptionRva -or -not $faultThread.Success) { throw 'The DxUi crash probe lost its exception stream or original thread.' }
            $reader.BaseStream.Position = $exceptionRva
            $threadId = $reader.ReadUInt32()
            $null = $reader.ReadUInt32() # Alignment before MINIDUMP_EXCEPTION
            $exceptionCode = $reader.ReadUInt32()
            if ($threadId -ne [uint32]($faultThread.Groups[1].Value) -or $exceptionCode -ne 0xe0445855u) {
                throw ('DxUi crash dump has thread {0} and code 0x{1:x8}. Expected fault thread {2} and code 0xe0445855.' -f
                    $threadId, $exceptionCode, $faultThread.Groups[1].Value)
            }
        }
    } finally { $reader.Dispose() }
    Write-Host "PASS $probeKind crash probe: $($dumps[0].Name) ($([math]::Round($dumps[0].Length / 1KB)) KB)"

}
$global:LASTEXITCODE = 0

}

if('Runtime' -in $Suites){
Write-Host 'Running command-line help...' -ForegroundColor Cyan
$helpLog = Join-Path $evidence.Path 'RedPrism.help.log'
$helpErr = Join-Path $evidence.Path 'RedPrism.help.err.log'
$help = Start-Process -WindowStyle Hidden -FilePath $executable -ArgumentList @('--help') -Wait -PassThru `
    -RedirectStandardOutput $helpLog -RedirectStandardError $helpErr
if ($help.ExitCode -ne 0) {
    throw "RedPrism.exe --help exited with code $($help.ExitCode)."
}
$helpText = Get-Content -LiteralPath $helpLog -Raw -ErrorAction SilentlyContinue
if ($helpText -notmatch '--self-test' -or $helpText -notmatch '--dpi') {
    throw 'RedPrism.exe --help did not print the command catalog.'
}

$unknownLog = Join-Path $evidence.Path 'RedPrism.unknown.log'
$unknownErr = Join-Path $evidence.Path 'RedPrism.unknown.err.log'
$unknown = Start-Process -WindowStyle Hidden -FilePath $executable -ArgumentList @('--no-such-switch') -Wait -PassThru `
    -RedirectStandardOutput $unknownLog -RedirectStandardError $unknownErr
if ($unknown.ExitCode -ne 2) {
    throw "RedPrism.exe did not reject an unknown switch with exit code 2 (got $($unknown.ExitCode))."
}

Write-Host 'Running hidden WARP self-test...' -ForegroundColor Cyan
Invoke-CiInteractiveDesktopOperation -RequiresInteractiveDesktop $true -Operation {
$selfTest=$null
try {
$selfTestErr = Join-Path $evidence.Path 'RedPrism.self-test.err.log'
$selfTestLog = Join-Path $evidence.Path 'RedPrism.self-test.log'
$selfTest = Start-Process -WindowStyle Hidden -FilePath $executable -ArgumentList @('--self-test', '--warp') -PassThru `
    -RedirectStandardOutput $selfTestLog -RedirectStandardError $selfTestErr
$null = $selfTest.Handle
Write-Host "Hidden WARP self-test PID $($selfTest.Id); failure bound $SelfTestTimeoutSeconds seconds. This is not a performance qualification."
Import-Module (Join-Path $repoRoot 'Build/TestProcess.psm1') -Force
$selfTestObservation = Wait-RedPrismTestProcess -Process $selfTest -StandardErrorPath $selfTestErr `
    -TerminalFailureLine 'Clipboard host work did not acknowledge within the bounded wait.' `
    -TimeoutMilliseconds ($SelfTestTimeoutSeconds * 1000)
if ($selfTestObservation.Status -cne 'Exited') {
    # Preserve the last phase markers in the runner log as well as the original files.
    foreach ($stream in @($selfTestLog, $selfTestErr)) {
        foreach ($line in (Get-Content -LiteralPath $stream -Tail 16 -ErrorAction SilentlyContinue)) {
            Write-Host $line
        }
    }
}
if ($selfTestObservation.Status -ceq 'TerminalFailure') {
    throw "RedPrism.exe --self-test --warp reported terminal clipboard acknowledgement failure but did not exit within the 5-second exit grace (PID $($selfTest.Id)). Logs: $selfTestLog; $selfTestErr."
}
if ($selfTestObservation.Status -cne 'Exited') {
    # AGENTS.md: never terminate a RedPrism.exe this script did not confirm is safe to close. Report the PID and
    # leave it running rather than kill it (RF-702).
    throw "RedPrism.exe --self-test --warp did not finish within $selfTestTimeoutSeconds s (PID $($selfTest.Id) is still running; report it, do not kill it)."
}
# The process has exited; finish asynchronous redirected-stream handlers before inspecting or archiving logs.
$selfTest.WaitForExit()
if ($selfTest.ExitCode -ne 0) {
    $selfTestText = (Get-Content -LiteralPath $selfTestErr -Tail 15 -ErrorAction SilentlyContinue) -join "`n"
    $selfTestOutput = (Get-Content -LiteralPath $selfTestLog -Tail 15 -ErrorAction SilentlyContinue) -join "`n"
    throw "RedPrism.exe --self-test --warp exited with code $($selfTest.ExitCode). Logs: $selfTestLog; $selfTestErr. $selfTestOutput`n$selfTestText"
}
if ($selfTestObservation.TerminalFailureObserved) {
    throw "RedPrism.exe --self-test --warp reported terminal clipboard acknowledgement failure before exiting (code $($selfTest.ExitCode)). Logs: $selfTestLog; $selfTestErr."
}
Write-Host "PASS hidden WARP self-test: $selfTestLog" -ForegroundColor Green
}finally{
    if($null -ne $selfTest){
        if(-not $selfTest.HasExited){
            try {
                Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.Policy.psm1')
                # Keep raw stack memory outside the normal test-run upload tree.
                $stackRoot = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $repoRoot '.build/private-test-stacks')
                $null = [IO.Directory]::CreateDirectory($stackRoot)
                $stackPath = Join-Path $stackRoot ([guid]::NewGuid().ToString('N') + '.dmp')
                Complete-RedPrismOwnedTestProcess -Process $selfTest -Executable $executable -StackPath $stackPath `
                    -RecordPath (Join-Path $evidence.Path 'RedPrism.self-test.settlement.json')
            }
            catch {
                Write-Warning "Could not settle owned WARP child $($selfTest.Id): $($_.Exception.Message)"
            }
            while (-not $selfTest.WaitForExit(5000)) {
                Write-Warning "Retaining shared clipboard admission pending exact child exit (PID $($selfTest.Id))."
            }
        }
        $selfTest.Dispose()
    }
}
}

}

if('Performance' -in $Suites){
Write-Host 'Running kernel benchmark smoke...' -ForegroundColor Cyan
$kernelSmokeLog = Join-Path $evidence.Path 'RedPrism.kernels-smoke.log'
$kernelSmokeErr = Join-Path $evidence.Path 'RedPrism.kernels-smoke.err.log'
$kernelSmoke = Start-Process -WindowStyle Hidden -FilePath $executable -ArgumentList @('--bench', 'kernels-smoke', '--isa', 'scalar') `
    -PassThru -RedirectStandardOutput $kernelSmokeLog -RedirectStandardError $kernelSmokeErr
$null = $kernelSmoke.Handle
$kernelSmokeTimeoutSeconds = 60
if (-not $kernelSmoke.WaitForExit($kernelSmokeTimeoutSeconds * 1000)) {
    throw "RedPrism.exe --bench kernels-smoke did not finish within $kernelSmokeTimeoutSeconds s (PID $($kernelSmoke.Id) is still running; report it, do not kill it)."
}
if ($kernelSmoke.ExitCode -ne 0) {
    $kernelSmokeError = Get-Content -LiteralPath $kernelSmokeErr -Raw -ErrorAction SilentlyContinue
    throw "RedPrism.exe --bench kernels-smoke exited with code $($kernelSmoke.ExitCode). $kernelSmokeError"
}
$kernelSmokeLines = @(Get-Content -LiteralPath $kernelSmokeLog -ErrorAction SilentlyContinue)
$kernelOperationRows = @($kernelSmokeLines | Where-Object { $_ -match '^KERNEL BENCH name=' })
if ($kernelOperationRows.Count -ne 13) {
    throw "RedPrism.exe --bench kernels-smoke printed $($kernelOperationRows.Count) operation rows, expected 13 ($kernelSmokeLog)."
}
$kernelNames = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
$kernelChecksums = @{}
foreach ($row in $kernelOperationRows) {
    if ($row -match '^KERNEL BENCH name=(?<name>[A-Za-z0-9_]+) width=32 height=24 samples=2 warmup=1 median_ms=\S+ p95_ms=\S+ max_ms=\S+ checksum=(?<checksum>[0-9A-Fa-f]+) arch=\S+ config=\S+ isa=scalar$') {
        $kernelName = $Matches['name']
        $kernelChecksums[$kernelName] = $Matches['checksum']
    } else {
        throw "Malformed kernel benchmark smoke operation row: $row"
    }
    if (-not $kernelNames.Add($kernelName)) {
        throw "Duplicate kernel benchmark smoke operation: $kernelName"
    }
}
$kernelReports = @($kernelSmokeLines | Where-Object { $_ -match '^KERNEL BENCH REPORT\b' })
if ($kernelReports.Count -ne 1 -or $kernelReports[0] -notmatch '^KERNEL BENCH REPORT status=ok width=32 height=24 operations=13 arch=\S+ config=\S+$') {
    throw "RedPrism.exe --bench kernels-smoke did not print exactly one valid completion report ($kernelSmokeLog)."
}
$bufferRows = @($kernelSmokeLines | Where-Object { $_ -match '^BUFFER BENCH name=' })
$bufferNames = @{ levels = 'levels_scalar'; hue_saturation = 'hue_saturation_scalar'; uniform_noise = 'uniform_noise_scalar' }
if ($bufferRows.Count -ne 3) {
    throw "Expected three buffer comparison rows, got $($bufferRows.Count)."
}
foreach ($row in $bufferRows) {
    if ($row -notmatch '^BUFFER BENCH name=(?<name>[A-Za-z0-9_]+) width=32 height=24 samples=2 warmup=1 copy_median_ms=\S+ adopt_median_ms=\S+ median_saved_ms=\S+ median_speedup=\S+ checksum=(?<checksum>[0-9A-Fa-f]+) arch=\S+ config=\S+$') {
        throw "Malformed buffer comparison row: $row"
    }
    $bufferName = $Matches['name']
    if (-not $bufferNames.ContainsKey($bufferName) -or $Matches['checksum'] -ne $kernelChecksums[$bufferNames[$bufferName]]) {
        throw "Unknown, duplicate or mismatched buffer comparison: $row"
    }
    $bufferNames.Remove($bufferName)
}
$bufferReports = @($kernelSmokeLines | Where-Object { $_ -match '^BUFFER BENCH REPORT\b' })
if ($bufferReports.Count -ne 1 -or $bufferReports[0] -notmatch '^BUFFER BENCH REPORT status=ok width=32 height=24 operations=3 arch=\S+ config=\S+$') {
    throw 'Missing or malformed buffer comparison completion report.'
}
Write-Host 'PASS kernel benchmark smoke: 13 operations and 3 equivalent copy/adopt pairs, 32x24, 2 samples each'

Write-Host 'Running UI benchmark smoke...' -ForegroundColor Cyan
& (Join-Path $repoRoot 'Tests\BuildProcessTests\UiBenchmarkSmokeTests.ps1') `
    -ExecutablePath $executable -OutputDirectory $evidence.Path
if ($LASTEXITCODE -ne 0) {
    throw "UI benchmark smoke failed with exit code $LASTEXITCODE."
}
$global:LASTEXITCODE = 0

Write-Host 'Running prepared display benchmark smoke...' -ForegroundColor Cyan
& (Join-Path $repoRoot 'Tests\BuildProcessTests\UiBenchmarkSmokeTests.ps1') `
    -ExecutablePath $executable -OutputDirectory $evidence.Path -DisplayRoute prepared
if ($LASTEXITCODE -ne 0) {
    throw "Prepared display benchmark smoke failed with exit code $LASTEXITCODE."
}
$global:LASTEXITCODE = 0

Write-Host 'Running prepared Size final-publication benchmark smoke...' -ForegroundColor Cyan
& (Join-Path $repoRoot 'Tests\BuildProcessTests\UiBenchmarkSmokeTests.ps1') `
    -ExecutablePath $executable -OutputDirectory $evidence.Path -DisplayRoute size-prepared
if ($LASTEXITCODE -ne 0) {
    throw "Prepared Size final-publication benchmark smoke failed with exit code $LASTEXITCODE."
}
$global:LASTEXITCODE = 0

foreach ($cancelRoute in @('direct', 'prepared')) {
    Write-Host "Running UI cancellation smoke ($cancelRoute)..." -ForegroundColor Cyan
    & (Join-Path $repoRoot 'Tests\BuildProcessTests\UiCancellationBenchmarkSmokeTests.ps1') `
        -ExecutablePath $executable -OutputDirectory $evidence.Path -DisplayRoute $cancelRoute
    if ($LASTEXITCODE -ne 0) { throw "UI cancellation smoke ($cancelRoute) failed with exit code $LASTEXITCODE." }
    $global:LASTEXITCODE = 0
}

Write-Host 'Running prepared layer-row benchmark smoke...' -ForegroundColor Cyan
& (Join-Path $repoRoot 'Tests\BuildProcessTests\LayerRowsBenchmarkSmokeTests.ps1') `
    -ExecutablePath $executable -OutputDirectory $evidence.Path
if ($LASTEXITCODE -ne 0) {
    throw "Layer-row benchmark smoke failed with exit code $LASTEXITCODE."
}
$global:LASTEXITCODE = 0

}

if('Performance' -in $Suites){
$foreignIsa = if ($Platform -eq 'x64') { 'neon' } else { 'sse2' }
foreach ($isaCase in @(
    @{ Name = 'not-implemented'; Value = 'avx512'; Pattern = 'not implemented' },
    @{ Name = 'unsupported'; Value = $foreignIsa; Pattern = 'not supported' },
    @{ Name = 'malformed'; Value = 'auto'; Pattern = 'Unknown argument' }
)) {
    $isaError = Join-Path $evidence.Path "RedPrism.isa-$($isaCase.Name).err.log"
    $isaOutput = Join-Path $evidence.Path "RedPrism.isa-$($isaCase.Name).log"
    $isaProcess = Start-Process -WindowStyle Hidden -FilePath $executable `
        -ArgumentList @('--bench', 'kernels-smoke', '--isa', $isaCase.Value) -PassThru `
        -RedirectStandardOutput $isaOutput -RedirectStandardError $isaError
    $null = $isaProcess.Handle
    if (-not $isaProcess.WaitForExit(30000)) {
        throw "ISA refusal did not exit (PID $($isaProcess.Id)); it was not terminated."
    }
    if ($isaProcess.ExitCode -ne 2 -or (Get-Content -LiteralPath $isaError -Raw) -notmatch $isaCase.Pattern) {
        throw "ISA refusal $($isaCase.Name) did not return its expected diagnostic and exit 2."
    }
    Write-Host "PASS kernel-isa.$($isaCase.Name)"
}

}

Write-Host 'Validating DxUi provenance...' -ForegroundColor Cyan
Import-Module (Join-Path $repoRoot 'Build\DxUiProvenance.psm1') -Force
if (-not $localSdkMode) {
Assert-RedPrismDxUiProvenance -OutputRoot $outputRoot -LockFile (Join-Path $repoRoot 'Dependencies\DxUi.lock.json') `
    -Platform $Platform -Configuration $Configuration
}
if('Captures' -in $Suites){
Write-Host 'Capturing harness screenshots (empty-document shell)...' -ForegroundColor Cyan
Add-Type -AssemblyName System.Drawing

function Test-RedPrismScreenshotContent {
    <#
    .SYNOPSIS
    Rejects a harness screenshot that is not a real capture. RF-701: the old gate only checked the 8-byte PNG
    signature, so all 27 captures of the 2026-09-21 run — every one a fully transparent client area — passed.
    This decodes the PNG and samples a grid of pixels across it, rejecting a capture that is too small to be a real
    client area, fully transparent, or a single uniform color.
    #>
    param([Parameter(Mandatory)] [string] $Path)

    $bitmap = [Drawing.Bitmap]::new($Path)
    try {
        $width = $bitmap.Width
        $height = $bitmap.Height
        if ($width -lt 32 -or $height -lt 32) {
            return "the captured size ${width}x${height} is too small to be a real client area"
        }
        $stepX = [Math]::Max(1, [int]($width / 96))
        $stepY = [Math]::Max(1, [int]($height / 96))
        $first = $bitmap.GetPixel(0, 0)
        $uniform = $true
        $transparent = $true
        for ($y = 0; $y -lt $height; $y += $stepY) {
            for ($x = 0; $x -lt $width; $x += $stepX) {
                $pixel = $bitmap.GetPixel($x, $y)
                if ($pixel.A -ne 0) {
                    $transparent = $false
                }
                if ($pixel.ToArgb() -ne $first.ToArgb()) {
                    $uniform = $false
                }
            }
        }
        if ($transparent) {
            return 'the captured client area is fully transparent'
        }
        if ($uniform) {
            return 'the captured client area is a single uniform color'
        }
        return $null
    } finally {
        $bitmap.Dispose()
    }
}

$shotDir = Join-Path $evidence.Path 'screenshots'
New-Item -ItemType Directory -Path $shotDir -Force | Out-Null
foreach ($shotCase in @(@{ dpi = 96; demo = '' }, @{ dpi = 144; demo = '' }, @{ dpi = 96; demo = 'transform' }, @{ dpi = 96; demo = 'selection' }, @{ dpi = 96; demo = 'brush' }, @{ dpi = 96; demo = 'retouch' }, @{ dpi = 96; demo = 'adjust' }, @{ dpi = 96; demo = 'canvassize' }, @{ dpi = 96; demo = 'crop' })) {
    $dpi = $shotCase.dpi
    $demo = $shotCase.demo
    $shotName = if ($demo) { "$demo-$dpi" } else { "empty-shell-$dpi" }
    $shotPath = Join-Path $shotDir "$shotName-$Platform-$($Configuration -replace '\s','').png"
    $shotLog = Join-Path $evidence.Path "RedPrism.screenshot-$shotName.log"
    $shotErr = Join-Path $evidence.Path "RedPrism.screenshot-$shotName.err.log"
    # The path is quoted as its own argument: Start-Process -ArgumentList joins array elements with a bare space and
    # does not quote them itself, so an unquoted path with a space (a username, "Program Files", ...) would split
    # into two arguments (the crash probe below already quotes its directory the same way).
    $captureSwitch = if ($dpi -eq 96) { '--capture' } else { '--screenshot' }
    $shotArgs = @($captureSwitch, ('"' + $shotPath + '"'), '--warp', '--dpi', "$dpi")
    if ($demo) { $shotArgs += @('--demo', $demo) }
    $shot = Start-Process -WindowStyle Hidden -FilePath $executable -ArgumentList $shotArgs `
        -PassThru -RedirectStandardOutput $shotLog -RedirectStandardError $shotErr
    try {
    $null = $shot.Handle
    if (-not $shot.WaitForExit(60000)) {
        throw "RedPrism.exe --screenshot ($shotName) did not exit within 60 seconds; PID $($shot.Id) was not terminated."
    }
    if ($shot.ExitCode -eq 8) {
        # WP4: RedPrism returns 8 only when the harness capture path is unsupported on this host. Any other
        # nonzero exit (including the distinct "capture failed" code) is a real failure below, not a skip.
        $skip = "SKIP harness screenshot ($shotName): capture unsupported (exit 8)."
        $suiteSkips['Captures'].Add($skip)
        Write-Host $skip -ForegroundColor Yellow
        continue
    }
    if ($shot.ExitCode -ne 0) {
        throw "RedPrism.exe --screenshot ($shotName) exited with code $($shot.ExitCode)."
    }
    if (-not (Test-Path -LiteralPath $shotPath -PathType Leaf)) {
        throw "Screenshot was not written: $shotPath"
    }
    $header = [IO.File]::ReadAllBytes($shotPath)
    if ($header.Length -lt 8 -or $header[0] -ne 0x89 -or $header[1] -ne 0x50 -or $header[2] -ne 0x4E -or $header[3] -ne 0x47) {
        throw "Screenshot is not a PNG: $shotPath"
    }
    $problem = Test-RedPrismScreenshotContent -Path $shotPath
    if ($problem) {
        throw "Screenshot ($shotName) failed content validation: $problem ($shotPath)."
    }
    Write-Host "PASS harness screenshot ($shotName): $shotPath"
    } finally {
        if (-not $shot.HasExited) {
            Write-Warning "Waiting for owned screenshot process $($shot.Id) to exit before releasing its SDK/evidence inputs."
            $shot.WaitForExit()
        }
        $shot.Dispose()
    }
}

}

$resultReceipt=[ordered]@{
    schemaVersion=1; platform=$Platform; configuration=$Configuration; passed=$true
    countUnit='suite'; discovered=@($Suites); executed=@($Suites); filtered=$false
}
$receiptName='normal-suites.json'
if ($localSdkMode) {
    Close-CiLocalSdkApplicationRuntimeInput $runtimeInput
    $receiptName='local-sdk-runtime.json'
    $resultReceipt.role='LocalUnpinnedApplicationRuntimeResult'
    $resultReceipt.recipe='LocalUnpinnedReleaseSdk'
    $resultReceipt.buildReceipt=$LocalSdkBuildReceipt
    $resultReceipt.buildReceiptSha256=$LocalSdkBuildSha256
    $resultReceipt.sourceBytes=$runtimeInput.Build.sourceBytes
    $resultReceipt.engineInputs=$runtimeInput.Build.engineInputs
    $resultReceipt.dependency=$runtimeInput.Build.dependency
    $resultReceipt.runtimeBytesDigest=$runtimeInput.Build.runtimeBytes.digest
    $resultReceipt.testsExecuted=$true
    $resultReceipt.repositoryQualified=$false
    $resultReceipt.productionQualified=$false
}
if (-not $localSdkMode) {
    $finalKey = Get-ScopedBuildAttestationKey -Root $repoRoot -Platform $Platform -Configuration $Configuration -BuildNumber $info.FileBuildPart
    if ($finalKey -cne $attestationKey) {
        throw 'The source, artifacts or toolchain changed during native execution; suite reports were not published.'
    }
    $suffix = if ($instrumented) { '.instrumented.json' } else { '.json' }
    foreach ($scope in $Suites | Where-Object { $_ -ne 'Tooling' }) {
        $suiteReport = [ordered]@{
            schemaVersion = 1
            suite = $scope
            platform = $Platform
            configuration = $Configuration
            exitCode = 0
            skips = @($suiteSkips[$scope].ToArray())
        }
        Publish-TestRunEvidenceReceipt -Run $evidence -Name "$scope-$Platform-$Configuration$suffix" -Receipt $suiteReport
    }
}
Publish-TestRunEvidenceReceipt -Run $evidence -Name $receiptName -Receipt $resultReceipt
$runPassed = $true
} catch {
    $runFailure = $_
    throw
} finally {
    $env:TEMP = $previousTemp
    $env:TMP = $previousTmp
    $env:REDPRISM_PERF_ROOT = $previousPerfRoot
    try { Complete-TestRunEvidence -Run $evidence -Passed $runPassed }
    catch {
        if ($null -eq $runFailure) { throw }
        # Preserve the original native/timeout failure when an active writer prevents lossless finalization.
        Write-Warning ('Test-run evidence finalization also failed: ' + $_.Exception.Message)
    }
}
Write-Host ('Selected suites passed: '+($Suites -join ', ')+'. Unselected/manual/platform/resource coverage remains NOT_EVALUATED.') -ForegroundColor Green
if ($localSdkMode) { Write-Host 'LOCAL_UNPINNED_RUNTIME: ordinary local/main, repository and production gates remain NOT_EVALUATED.' }
exit 0
} finally {
    if ($null -ne $iterationLease) { Exit-ScopedProfileLease -Lease $iterationLease }
}
} catch {
    $runtimeFailure=$_
    throw
} finally {
    if ($null -ne $runtimeInput -and -not $runtimeInput.Closed) {
        try { Close-CiLocalSdkApplicationRuntimeInput $runtimeInput }
        catch {
            if ($null -eq $runtimeFailure) { throw }
            Write-Warning ('Local SDK runtime close also failed: '+$_.Exception.Message)
        }
    }
}

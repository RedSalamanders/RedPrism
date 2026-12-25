<#
.SYNOPSIS
Builds RedPrism (Release) and produces the portable ZIP with its checksum, then proves the package runs from a
clean extraction. Contract: Specs/Build/Build_Packaging.md.

.PARAMETER Platform
x64 or ARM64. The smoke runs only when this host can execute the platform.

.PARAMETER SkipBuild
Package the existing .build\<Platform>\Release output without building.

.PARAMETER SkipSmoke
Skip the clean-extraction smoke (it is skipped anyway when the host cannot run the platform).

.PARAMETER OutputDirectory
Where the ZIP, its .sha256 and the staging folder go. Default: .build\packages (never committed).

.PARAMETER BuildNumber
Overrides the Git commit count that build.ps1 stamps as the third version field.
.PARAMETER DxUiSdkInputDescriptor
Reopens the exact production SDK before copying its verified notice payload.
.PARAMETER CiSmokeResultPath
Unique hosted result path beneath .build/logs/package-smoke. Records the clean-extraction outcome and ZIP digest.
.PARAMETER CiEngineRoot
Exact engine checkout for the hosted result writer. Defaults to .ci-engine.
#>
#Requires -Version 7.4
[CmdletBinding()]
param(
    [ValidateSet('x64', 'ARM64')]
    [string] $Platform = 'x64',

    [switch] $SkipBuild,

    [switch] $SkipSmoke,

    [string] $OutputDirectory = '',

    [ValidateRange(0, 65535)]
    [int] $BuildNumber = 0,
    [string] $DxUiSdkInputDescriptor = '',
    [string] $CiSmokeResultPath = '',
    [string] $CiEngineRoot = (Join-Path $PSScriptRoot '.ci-engine')
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$env:RedPrismEnableTests = 'false'

$repoRoot = Split-Path -Parent $PSCommandPath
$Configuration = 'Release' # the Debug CRT is not redistributable: a package is always Release
$outputRoot = Join-Path $repoRoot ".build\$Platform\$Configuration"
$executable = Join-Path $outputRoot 'RedPrism.exe'
if (-not $OutputDirectory) {
    $OutputDirectory = Join-Path $repoRoot '.build\packages'
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null

function Find-Dumpbin([string] $VisualStudio) {
    if (-not $VisualStudio) {
        return $null
    }
    $hostFolder = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'Hostarm64\arm64' } else { 'Hostx64\x64' }
    $candidates = @(Get-ChildItem -Path (Join-Path $VisualStudio "VC\Tools\MSVC\*\bin\$hostFolder\dumpbin.exe") -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending)
    if ($candidates.Count -eq 0) {
        return $null
    }
    return $candidates[0].FullName
}

function Find-RedistCrt([string] $VisualStudio, [string] $RedistPlatform) {
    if (-not $VisualStudio) {
        return $null
    }
    $candidates = @(Get-ChildItem -Path (Join-Path $VisualStudio "VC\Redist\MSVC\*\$RedistPlatform\Microsoft.VC*.CRT") -Directory -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending)
    if ($candidates.Count -eq 0) {
        return $null
    }
    return $candidates[0].FullName
}

# The DLL names a module imports, as dumpbin lists them (empty when dumpbin is unavailable).
function Get-Dependents([string] $Module, [string] $Dumpbin) {
    if (-not $Dumpbin) {
        return @()
    }
    $lines = & $Dumpbin /nologo /dependents $Module 2>$null
    $names = @()
    foreach ($line in $lines) {
        if ($line -match '^\s+(\S+\.dll)\s*$') {
            $names += $Matches[1]
        }
    }
    return $names
}

# ── Build ────────────────────────────────────────────────────────────────────
if (-not $SkipBuild) {
    & (Join-Path $repoRoot 'build.ps1') -Platform $Platform -Configuration $Configuration -BuildNumber $BuildNumber -ProductionOnly -DxUiSdkInputDescriptor $DxUiSdkInputDescriptor
    if ($LASTEXITCODE -ne 0) {
        throw "build.ps1 failed with exit code $LASTEXITCODE."
    }
}
# The nested build reloads discovery in its own scope. Bind the package caller after it returns.
Import-Module (Join-Path $repoRoot 'Build/VisualStudioDiscovery.psm1') -Scope Local -Force
Import-Module (Join-Path $repoRoot 'Build/ScopedTesting.psm1') -Force
$effectiveBuildNumber = if ($BuildNumber -gt 0) { $BuildNumber } else { Get-ScopedBuildNumber -Root $repoRoot -BaseRef HEAD }
$attestation = Join-Path $outputRoot 'build-attestation.json'
$attestationKey = Get-ScopedBuildAttestationKey -Root $repoRoot -Platform $Platform -Configuration $Configuration -BuildNumber $effectiveBuildNumber -EnableTests $false
if (-not (Test-ScopedReceipt -Path $attestation -Identity $attestationKey)) {
    throw 'Packaging requires an exact current test-disabled production build receipt.'
}
if (-not (Test-Path -LiteralPath $executable)) {
    throw "No Release build to package: $executable"
}
Import-Module (Join-Path $repoRoot 'Build/DxUiProvenance.psm1') -Force
Assert-RedPrismDxUiProvenance -OutputRoot $outputRoot -LockFile (Join-Path $repoRoot 'Dependencies/DxUi.lock.json') -Platform $Platform -Configuration Release
$record=Get-Content (Join-Path $outputRoot 'DxUi.provenance.json') -Raw|ConvertFrom-Json
$sdk=$null;$packageFailure=$null
try{
$knownSdkRecipes=@('PinnedReleaseSdkV1','PinnedQualifiedReleaseSdkV2')
if(-not $record.PSObject.Properties['dependencyRecipe'] -or $record.dependencyRecipe.recipe -cnotin (@('PinnedSource')+$knownSdkRecipes)){throw 'Unsupported or missing build dependency recipe; rebuild through the reviewed entrypoint.'}
if($record.dependencyRecipe.recipe -cin $knownSdkRecipes){
    if(-not $DxUiSdkInputDescriptor){throw 'Reopen the original production SDK using -DxUiSdkInputDescriptor before packaging its notices.'}
    Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.SdkConsumer.psm1')
    $sdk=Open-CiApplicationSdkInput -ProjectRoot $repoRoot -Descriptor $DxUiSdkInputDescriptor -Platform $Platform -Configuration Release -MSBuildPath (Find-RedPrismMSBuild)
    if($null -eq $sdk -or $sdk.Evidence.inputKey -cne $record.dependencyRecipe.inputKey -or $sdk.Evidence.manifestSha256 -cne $record.dependencyRecipe.manifestSha256){throw 'Package SDK does not match the actual production build inputs.'}
}

# ── Version identity (Common/Version.h stays authoritative; the executable carries it) ─────────────────────────
$info = [Diagnostics.FileVersionInfo]::GetVersionInfo($executable)
if ($info.OriginalFilename -ne 'RedPrism.exe' -or $info.ProductName -ne 'RedPrism') {
    throw 'RedPrism.exe is missing its Windows version identity.'
}
$version = '{0}.{1}.{2}' -f $info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart
$packageName = "RedPrism-$version-$Platform"
Write-Host ("Package: {0} (file version {1})" -f $packageName, $info.FileVersion) -ForegroundColor Magenta

# ── Stage ────────────────────────────────────────────────────────────────────
$stageRoot = Join-Path $OutputDirectory 'stage'
$stage = Join-Path $stageRoot $packageName
if (Test-Path -LiteralPath $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
New-Item -ItemType Directory -Path $stage -Force | Out-Null
Copy-Item -LiteralPath $executable -Destination $stage

$visualStudio = Find-RedPrismVisualStudioInstallationPath
$dumpbin = Find-Dumpbin -VisualStudio $visualStudio
$redistPlatform = if ($Platform -eq 'ARM64') { 'arm64' } else { 'x64' }
$redistCrt = Find-RedistCrt -VisualStudio $visualStudio -RedistPlatform $redistPlatform
if (-not $redistCrt) {
    throw 'The Visual C++ redistributable CRT folder was not found under Visual Studio (VC\Redist\MSVC\<version>\<platform>\Microsoft.VC*.CRT).'
}

$staged = [ordered] @{ 'RedPrism.exe' = $executable }
if ($dumpbin) {
    # Walk the import tables from the executable: a dependency next to the executable (vcpkg's app-local copies)
    # or in the redistributable CRT folder is staged and walked in turn; everything else is Windows' own.
    $queue = [Collections.Generic.Queue[string]]::new()
    $queue.Enqueue($executable)
    while ($queue.Count -gt 0) {
        $module = $queue.Dequeue()
        foreach ($name in (Get-Dependents -Module $module -Dumpbin $dumpbin)) {
            if ($staged.Contains($name)) {
                continue
            }
            $local = Join-Path $outputRoot $name
            $redist = Join-Path $redistCrt $name
            $source = if (Test-Path -LiteralPath $local) { $local } elseif (Test-Path -LiteralPath $redist) { $redist } else { $null }
            if ($source) {
                $staged[$name] = $source
                Copy-Item -LiteralPath $source -Destination $stage
                $queue.Enqueue($source)
            }
        }
    }
} else {
    Write-Warning 'dumpbin was not found: staging every DLL next to the executable and the standard CRT set.'
    foreach ($dll in Get-ChildItem -LiteralPath $outputRoot -Filter '*.dll') {
        $staged[$dll.Name] = $dll.FullName
        Copy-Item -LiteralPath $dll.FullName -Destination $stage
    }
    foreach ($name in 'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'msvcp140_atomic_wait.dll', 'msvcp140_codecvt_ids.dll') {
        $redist = Join-Path $redistCrt $name
        if (Test-Path -LiteralPath $redist) {
            $staged[$name] = $redist
            Copy-Item -LiteralPath $redist -Destination $stage
        }
    }
}

# Third-party notices for the libraries the package carries or compiles in.
$scope = if ($Platform -eq 'ARM64') { 'arm64' } else { 'x64' }
$triplet = if ($Platform -eq 'ARM64') { 'arm64-windows' } else { 'x64-windows' }
$share = Join-Path $repoRoot ".build\vcpkg_installed\$scope\$triplet\share"
$notices = Join-Path $stage 'ThirdPartyNotices'
New-Item -ItemType Directory -Path $notices -Force | Out-Null
Import-Module (Join-Path $repoRoot 'Build/PackageNotices.psm1') -Force
$packageNoticeHashes = Write-RedPrismPackageNoticeIndex -Repository $repoRoot -Stage $stage
foreach ($port in 'yyjson', 'libzip', 'zlib', 'clipper2', 'wil') {
    $copyright = Join-Path $share "$port\copyright"
    Copy-Item -LiteralPath $copyright -Destination (Join-Path $notices "$port.txt")
    $packageNoticeHashes["ThirdPartyNotices/$port.txt"] = (Get-FileHash -LiteralPath $copyright -Algorithm SHA256).Hash
}
# Keep the linked DxUi library's notices with the package and bind them to its production input.
if ($null -ne $sdk) {
    $sdkNotices = Join-Path $sdk.SdkRoot 'licenses'
    Copy-Item -LiteralPath $sdkNotices -Destination (Join-Path $notices 'DxUiSdk') -Recurse
    foreach ($notice in Get-ChildItem -LiteralPath $sdkNotices -File -Recurse) {
        $relative = [IO.Path]::GetRelativePath($sdkNotices, $notice.FullName).Replace('\', '/')
        $packageNoticeHashes["ThirdPartyNotices/DxUiSdk/$relative"] = (Get-FileHash -LiteralPath $notice.FullName -Algorithm SHA256).Hash
    }
} else {
    $dxUiLock = Get-Content -Raw -LiteralPath (Join-Path $repoRoot 'Dependencies/DxUi.lock.json') | ConvertFrom-Json
    Import-Module (Join-Path $repoRoot 'Build/DxUiPaths.psm1') -Force
    $dxUiSource = Get-DxUiSourcePath -DependencyRoot (Join-Path $repoRoot '.build/dependencies/DxUi') -Commit $dxUiLock.commit
    $noticeFiles = [ordered]@{
        'dxui.txt'              = 'LICENSE.txt'
        'dxui-wil.txt'          = 'docs/licenses/WIL.txt'
        'dxui-katex.txt'        = 'docs/licenses/katex.txt'
        'dxui-libfyaml.txt'     = 'ThirdParty/libfyaml/0.9.4/LICENSE'
        'dxui-libfyaml-xxhash.txt' = 'ThirdParty/libfyaml/0.9.4/LICENSE-xxHash.txt'
        'dxui-tomlplusplus.txt' = 'docs/licenses/tomlplusplus.txt'
        'dxui-unicode.txt'      = 'docs/licenses/Unicode.txt'
        'dxui-whatwg.txt'       = 'docs/licenses/WHATWG.txt'
    }
    $sourceCommit = & git -C $dxUiSource rev-parse HEAD
    if ($LASTEXITCODE -ne 0 -or $sourceCommit -cne $dxUiLock.commit) {
        throw "The DxUi notice checkout does not match the production pin $($dxUiLock.commit)."
    }
    $noticeChanges = & git -C $dxUiSource status --porcelain --untracked-files=no -- 'THIRD-PARTY-NOTICES.md' @($noticeFiles.Values)
    if ($LASTEXITCODE -ne 0 -or $noticeChanges) {
        throw "The pinned DxUi notices contain local changes under $dxUiSource."
    }
    $noticeLinks = @{}
    foreach ($name in $noticeFiles.Keys) {
        $sourceFile = Join-Path $dxUiSource $noticeFiles[$name]
        Copy-Item -LiteralPath $sourceFile -Destination (Join-Path $notices $name) -ErrorAction Stop
        $packageNoticeHashes["ThirdPartyNotices/$name"] = (Get-FileHash -LiteralPath $sourceFile -Algorithm SHA256).Hash
        $noticeLinks[$noticeFiles[$name]] = $name
    }
    $sourceNotice = [IO.File]::ReadAllText((Join-Path $dxUiSource 'THIRD-PARTY-NOTICES.md'))
    $packagedNotice = Convert-RedPrismPackageNoticeLinks -Text $sourceNotice -LocalLinks $noticeLinks `
        -SourceRoot "$($dxUiLock.repository)/blob/$($dxUiLock.commit)"
    $noticePath = Join-Path $notices 'dxui-components.md'
    [IO.File]::WriteAllText($noticePath, $packagedNotice)
    $packageNoticeHashes['ThirdPartyNotices/dxui-components.md'] = (Get-FileHash -LiteralPath $noticePath -Algorithm SHA256).Hash
}

Copy-Item -LiteralPath (Join-Path $repoRoot 'docs\README.md') -Destination (Join-Path $stage 'README.md')
Copy-Item -LiteralPath (Join-Path $repoRoot 'docs\usage.md') -Destination (Join-Path $stage 'usage.md')
$settingsSchema = Join-Path $repoRoot 'Specs/SettingsStore.schema.json'
Copy-Item -LiteralPath $settingsSchema -Destination (Join-Path $stage 'SettingsStore.schema.json')

# ── ZIP + checksum ───────────────────────────────────────────────────────────
$zipPath = Join-Path $OutputDirectory "$packageName.zip"
Remove-Item -LiteralPath $zipPath, "$zipPath.sha256" -ErrorAction SilentlyContinue
Compress-Archive -LiteralPath $stage -DestinationPath $zipPath -CompressionLevel Optimal
Assert-RedPrismPackageNoticeArchive -ZipPath $zipPath -PackageName $packageName -ExpectedHashes $packageNoticeHashes
$hash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
[IO.File]::WriteAllText("$zipPath.sha256", "$hash *$packageName.zip`n")

# ── Clean-extraction smoke ───────────────────────────────────────────────────
if ($CiSmokeResultPath) { Import-Module (Join-Path $CiEngineRoot 'Tools/Modules/Ci.PackageSmoke.psm1') }
$smokeStatus = 'failed'
try {
    $canRun = $Platform -eq 'x64' -or $env:PROCESSOR_ARCHITECTURE -eq 'ARM64'
    if ($SkipSmoke) {
        $smokeStatus = 'skipped'
        Write-Host 'Smoke skipped (-SkipSmoke).' -ForegroundColor Yellow
    } elseif (-not $canRun) {
        $smokeStatus = 'skipped'
        Write-Host "Smoke skipped: this host cannot run $Platform." -ForegroundColor Yellow
    } else {
        Write-Host 'Clean-extraction smoke...' -ForegroundColor Cyan
        $smoke = Join-Path $OutputDirectory ("smoke-" + [guid]::NewGuid().ToString('N'))
        Expand-Archive -LiteralPath $zipPath -DestinationPath $smoke
        $extracted = Join-Path $smoke "$packageName\RedPrism.exe"
        if (-not (Test-Path -LiteralPath $extracted)) {
            throw "The ZIP did not extract to $packageName\RedPrism.exe."
        }
        $executableDirectory = Split-Path -Parent $extracted
        # Only what Windows itself provides is on the path, so a DLL the package forgot cannot be found elsewhere.
        $systemPath = "$env:SystemRoot\System32;$env:SystemRoot;$env:SystemRoot\System32\Wbem"
        $smokeLocalAppData = Join-Path $smoke 'localappdata'
        $smokeEnv = @{ Path = $systemPath; LOCALAPPDATA = $smokeLocalAppData }
        $assertCleanLocalAppData = {
            param([string]$Label)
            if (Test-Path -LiteralPath $smokeLocalAppData) {
                $created = @(Get-ChildItem -LiteralPath $smokeLocalAppData -Recurse -Force -ErrorAction SilentlyContinue)
                if ($created.Count -gt 0) {
                    throw "Extracted smoke '$Label' wrote files into isolated LOCALAPPDATA."
                }
            }
        }
        $helpLog = Join-Path $smoke 'help.log'
        $helpErr = Join-Path $smoke 'help.err.log'
        $help = Start-Process -FilePath $extracted -ArgumentList @('--help') -WorkingDirectory $executableDirectory -WindowStyle Hidden -Wait -PassThru `
            -RedirectStandardOutput $helpLog -RedirectStandardError $helpErr -Environment $smokeEnv
        $helpText = Get-Content -LiteralPath $helpLog -Raw -ErrorAction SilentlyContinue
        if ($help.ExitCode -ne 0 -or $helpText -notmatch '--capture.*--screenshot' -or
            $helpText -match '--self-test|--crash-probe|--bench|--demo|--dpi|--isa') {
            throw "The extracted RedPrism.exe --help exited with $($help.ExitCode) or leaked/omitted switches."
        }
        & $assertCleanLocalAppData 'help'
        $refusedCases = @(
            @{ name = 'self-test'; args = @('--self-test', '--warp') },
            @{ name = 'crash-probe'; args = @('--crash-probe', ('"' + (Join-Path $smoke 'probe-dir') + '"')) },
            @{ name = 'crash-probe-worker'; args = @('--crash-probe-worker') },
            @{ name = 'crash-probe-dxui'; args = @('--crash-probe-dxui') },
            @{ name = 'bench'; args = @('--bench', 'kernels-smoke') },
            @{ name = 'demo'; args = @('--demo', 'transform') },
            @{ name = 'dpi'; args = @('--dpi', '96') },
            @{ name = 'isa'; args = @('--isa', 'scalar') }
        )
        foreach ($case in $refusedCases) {
            $errLog = Join-Path $smoke ("refuse-" + $case.name + '.err.log')
            $refused = Start-Process -FilePath $extracted -ArgumentList $case.args -WorkingDirectory $executableDirectory -WindowStyle Hidden -Wait -PassThru `
                -RedirectStandardError $errLog -Environment $smokeEnv
            if ($refused.ExitCode -ne 2) {
                $errText = Get-Content -LiteralPath $errLog -Raw -ErrorAction SilentlyContinue
                throw "The extracted production binary did not refuse $($case.name) with exit 2 (exit $($refused.ExitCode)). $errText"
            }
            & $assertCleanLocalAppData ("refuse-" + $case.name)
        }
        foreach ($switch in @('--capture', '--screenshot')) {
            $name = $switch.TrimStart('-')
            $capture = Join-Path $smoke "portable-startup-$name.png"
            $captureErr = Join-Path $smoke "portable-startup-$name.err.log"
            $startup = Start-Process -FilePath $extracted -ArgumentList @($switch, ('"'+$capture+'"'), '--warp') -WorkingDirectory $executableDirectory -WindowStyle Hidden -Wait -PassThru `
                -RedirectStandardError $captureErr -Environment $smokeEnv
            if ($startup.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $capture -PathType Leaf) -or (Get-Item -LiteralPath $capture).Length -eq 0) {
                throw "The extracted production binary failed $switch using embedded resources (exit $($startup.ExitCode))."
            }
            & $assertCleanLocalAppData $name
        }
        $extractedSchema = Join-Path $executableDirectory 'SettingsStore.schema.json'
        if ((Get-FileHash -LiteralPath $settingsSchema).Hash -cne (Get-FileHash -LiteralPath $extractedSchema).Hash) {
            throw 'The packaged settings schema differs from the canonical authoring schema.'
        }
        $extractedInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo($extracted)
        if ($extractedInfo.FileVersion -ne $info.FileVersion) {
            throw 'The extracted executable does not carry the packaged version.'
        }
        $versionLog = Join-Path $smoke 'version.log'
        $versionErr = Join-Path $smoke 'version.err.log'
        $versionProbe = Start-Process -FilePath $extracted -ArgumentList @('--version') -WindowStyle Hidden -PassThru `
            -WorkingDirectory $executableDirectory -RedirectStandardOutput $versionLog -RedirectStandardError $versionErr -Environment @{ Path = $systemPath }
        if (-not $versionProbe.WaitForExit(30000)) {
            throw "The extracted RedPrism.exe --version did not exit within 30 seconds. Logs: $versionLog, $versionErr"
        }
        $versionText = [string](Get-Content -LiteralPath $versionLog -Raw -ErrorAction SilentlyContinue)
        if ($versionProbe.ExitCode -ne 0 -or $versionText.Trim() -cne $extractedInfo.FileVersion) {
            throw 'The extracted RedPrism.exe --version did not report its file version.'
        }
        Write-Host 'PASS clean-extraction smoke (help, test-mode refusal, hidden WARP capture and alias, settings schema, version command and identity)' -ForegroundColor Green
        $smokeStatus = 'passed'
    }
} finally {
    if ($CiSmokeResultPath) {
        Write-CiPackageSmokeResult -Root $repoRoot -Path $CiSmokeResultPath -Platform $Platform -Status $smokeStatus `
            -RunnableArchive $zipPath -RunnableSha256 $hash
    }
}

# ── Summary ──────────────────────────────────────────────────────────────────
if($null -ne $sdk){Close-CiPinnedSdkInput $sdk}
$zipItem = Get-Item -LiteralPath $zipPath
Write-Host ''
Write-Host ("Ready: {0} ({1} KB)" -f $zipItem.FullName, [math]::Round($zipItem.Length / 1KB)) -ForegroundColor Green
Write-Host ("SHA-256: {0}" -f $hash) -ForegroundColor DarkGray
Write-Host 'Contents:' -ForegroundColor DarkGray
foreach ($entry in Get-ChildItem -LiteralPath $stage -Recurse -File) {
    Write-Host ("  {0}" -f $entry.FullName.Substring($stage.Length + 1)) -ForegroundColor DarkGray
}
}catch{$packageFailure=$_;throw}
finally{if($null -ne $sdk -and -not $sdk.Closed){try{Close-CiPinnedSdkInput $sdk}catch{if($null -eq $packageFailure){throw}else{Write-Warning ('SDK package close also failed: '+$_.Exception.Message)}}}}

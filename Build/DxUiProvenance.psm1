# Bind ordinary product outputs to the exact restored DxUi source/archive and actual linker inputs.
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot 'DxUiOutputPath.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'DxUiPaths.psm1') -Force

function Write-RedPrismDxUiProvenance {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)][ValidateSet('x64', 'ARM64')][string] $Platform,
        [Parameter(Mandatory)][ValidateSet('Debug', 'Release', 'ASan Debug')][string] $Configuration,
        $SdkInput=$null
    )
    $ErrorActionPreference = 'Stop'
    $pin = Get-Content -Raw -LiteralPath (Join-Path $RepoRoot 'Dependencies/DxUi.lock.json') | ConvertFrom-Json
    $recipe=@{recipe='PinnedSource'}
    if($null -ne $SdkInput){
        if($SdkInput.Closed -or $Configuration -cne 'Release'){throw 'SDK provenance requires the active Release reader.'}
        $archive=Join-Path $SdkInput.SdkRoot "lib/$Platform/Release/DxUi.lib"
        $source=$SdkInput.Descriptor.Value.sourceRoot
        $consumerOutputRoot=$SdkInput.SdkRoot
        $identity=@{Fingerprint=$SdkInput.Evidence.inputKey;Identity=$SdkInput.Evidence.identity}
        $recipe=$SdkInput.Evidence
    }else{
    $dependencyRoot = Join-Path $RepoRoot '.build/dependencies/DxUi'
    $identity = Get-Content -Raw -LiteralPath (Join-Path $dependencyRoot "DxUi.identity.$Platform.json") | ConvertFrom-Json
    if ($identity.Identity.commit -cne $pin.commit -or $identity.Identity.apiRevision -ne $pin.apiRevision -or
        $identity.Identity.platform -cne $Platform) {
        throw 'Restored DxUi identity does not match the product pin/profile.'
    }
    $consumerOutputRoot = Read-RedPrismDxUiResolvedOutputRoot -DependencyRoot $dependencyRoot -Platform $Platform -BuildIdentity $identity
    $archive = Join-Path $consumerOutputRoot "$Platform/$Configuration/DxUi.lib"
    $source = Get-DxUiSourcePath -DependencyRoot $dependencyRoot -Commit $pin.commit
    $policy = Get-DxUiNativePolicyFields -RepoRoot $RepoRoot -DxUiRoot $source
    if ($identity.Identity.producerNativeBuildPolicySha256 -cne $policy.producerNativeBuildPolicySha256) {
        throw 'Restored DxUi identity does not match the pinned producer native build policy.'
    }
    }
    & (Join-Path $source 'Tools/validate_consumer.ps1') -DxUiRoot $source -LockFile (Join-Path $RepoRoot 'Dependencies/DxUi.lock.json')
    $output = Join-Path $RepoRoot ".build/$Platform/$Configuration"
    $tlog = Join-Path $RepoRoot ".build/Intermediate/$Platform/$Configuration/RedPrism/RedPrism.tlog/link.command.1.tlog"
    $linkCommand = [IO.File]::ReadAllText($tlog)
    if ($linkCommand.IndexOf($archive.Replace('/', '\'), [StringComparison]::OrdinalIgnoreCase) -lt 0) {
        throw "The RedPrism linker input does not name the current pinned archive: $archive"
    }
    $modules = @(
        [ordered]@{
            path = 'RedPrism.exe'
            sha256 = (Get-FileHash -LiteralPath (Join-Path $output 'RedPrism.exe') -Algorithm SHA256).Hash
            linkCommandSha256 = (Get-FileHash -LiteralPath $tlog -Algorithm SHA256).Hash
        }
    )
    $headers = (& git -C $source rev-parse HEAD:include).Trim()
    if ($LASTEXITCODE -ne 0) {
        throw 'Cannot identify the pinned public headers.'
    }
    $record = [ordered]@{
        repository = $pin.repository
        commit = $pin.commit
        apiRevision = $pin.apiRevision
        platform = $Platform
        configuration = $Configuration
        publicHeadersGitTree = $headers
        buildIdentity = $identity
        consumerOutputRoot = $consumerOutputRoot
        dependencyRecipe = $recipe
        archiveSha256 = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash
        modules = @($modules)
    }
    $path = Join-Path $output 'DxUi.provenance.json'
    $json = $record | ConvertTo-Json -Depth 7
    if (-not (Test-Path -LiteralPath $path) -or [IO.File]::ReadAllText($path) -ne $json) {
        [IO.File]::WriteAllText($path, $json, [Text.UTF8Encoding]::new($false))
    }
    return $path
}

function Assert-RedPrismDxUiProvenance {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $OutputRoot,
        [Parameter(Mandatory)][string] $LockFile,
        [Parameter(Mandatory)][ValidateSet('x64', 'ARM64')][string] $Platform,
        [Parameter(Mandatory)][ValidateSet('Debug', 'Release', 'ASan Debug')][string] $Configuration
    )
    $pin = Get-Content -Raw -LiteralPath $LockFile | ConvertFrom-Json
    $record = Get-Content -Raw -LiteralPath (Join-Path $OutputRoot 'DxUi.provenance.json') | ConvertFrom-Json
    if ($record.repository -cne $pin.repository -or $record.commit -cne $pin.commit -or $record.apiRevision -ne $pin.apiRevision -or
        $record.platform -cne $Platform -or $record.configuration -cne $Configuration) {
        throw 'Stale DxUi product provenance.'
    }
    $expected = @('RedPrism.exe')
    if (@($record.modules).Count -ne $expected.Count) {
        throw 'Incomplete DxUi module provenance.'
    }
    foreach ($name in $expected) {
        $entry = @($record.modules | Where-Object path -CEQ $name)
        if ($entry.Count -ne 1 -or (Get-FileHash -LiteralPath (Join-Path $OutputRoot $name) -Algorithm SHA256).Hash -cne $entry[0].sha256) {
            throw "Stale or missing DxUi consumer module: $name"
        }
    }
}

Export-ModuleMember -Function Write-RedPrismDxUiProvenance, Assert-RedPrismDxUiProvenance

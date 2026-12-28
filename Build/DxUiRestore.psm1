# The exact DxUi source pin, restored beside nothing else: a clone of the library checked out at the locked commit under
# .build\dependencies\DxUi\source\<commit>, with Git long paths and without the directories no build reads. restore-dxui.ps1
# validates and builds from it; this module only populates it, so a test can restore a fixture repository from a deep root.
# Plain ASCII and Windows PowerShell 5.1 compatible, like the script that imports it.
Set-StrictMode -Version Latest

# What the pinned checkout leaves out. A build, Tools/validate_consumer.ps1, Tools/ConsumerBuild.psm1 and vcpkg-install.ps1 need
# everything else (capabilities.json, Tools, Build, src, include, the vcpkg files and the root scripts) and read none of these.
# Measurements (thousands of retained receipts) and docs/gallery (rendered sheets) hold most of the files, and pins before API
# revision 3 kept tracked paths of up to 164 characters there and in Specs (176 on DxUi main for a while): a checkout from a
# deep root could not create them, which left the working tree dirty, and the pin validation then failed. A sparse checkout
# never creates them.
$script:RedPrismDxUiSparsePatterns = @('/*', '!/Measurements/', '!/docs/gallery/', '!/Specs/')

function Get-RedPrismDxUiSparsePatterns {
    <# The sparse-checkout patterns (non-cone mode: everything at the top, minus the directories above). #>
    [CmdletBinding()]
    param()
    return @($script:RedPrismDxUiSparsePatterns)
}

function Assert-RedPrismDxUiRestorePath([string] $Path) {
    $build = [IO.Path]::GetFullPath((Join-Path (Split-Path -Parent $PSScriptRoot) '.build'))
    $fullPath = [IO.Path]::GetFullPath($Path)
    if (-not $fullPath.StartsWith($build + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'DxUi restore paths must be inside the repository .build directory.'
    }
    for ($cursor = $fullPath; $cursor; $cursor = [IO.Path]::GetDirectoryName($cursor)) {
        try { $attributes = [IO.File]::GetAttributes($cursor) }
        catch [IO.FileNotFoundException] { $attributes = 0 }
        catch [IO.DirectoryNotFoundException] { $attributes = 0 }
        if ($attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Reparse path refused: $cursor" }
    }
    return $fullPath
}

function Restore-RedPrismDxUiSource {
    <# Stages a clean detached sparse checkout beside Destination and publishes it by rename.
       An existing Destination stays available for validate_consumer.ps1 to verify. CloneFrom is read-only.

       core.longpaths is given to clone as its own option, so it is stored in the new repository's configuration: the status the
       pin validation runs later needs it as much as the checkout does. A clone from a network URL is blobless, so only the
       files the sparse checkout names are downloaded; a clone from a local checkout copies it, which ignores a filter anyway. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $Repository,
        [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{40}$')][string] $Commit,
        [Parameter(Mandatory)][string] $Destination,
        [string] $CloneFrom = ''
    )
    $ErrorActionPreference = 'Stop'
    $target = Assert-RedPrismDxUiRestorePath ($PSCmdlet.GetUnresolvedProviderPathFromPSPath($Destination))
    if (Test-Path -LiteralPath $target) { return $Destination }
    $parent = Split-Path -Parent $target
    [void][IO.Directory]::CreateDirectory($parent)
    $stage = Assert-RedPrismDxUiRestorePath (Join-Path $parent ('~' + [guid]::NewGuid().ToString('N').Substring(0, 12)))
    [void](New-Item -ItemType Directory -Path $stage)
    $cloneSource = if ($CloneFrom) { $CloneFrom } else { "$Repository.git" }
    $cloneArguments = @('clone', '-c', 'core.longpaths=true', '--no-checkout', '--no-hardlinks')
    if (-not (Test-Path -LiteralPath $cloneSource -PathType Container)) {
        $cloneArguments += '--filter=blob:none'
    }
    try {
        & git -c core.longpaths=true @cloneArguments $cloneSource $stage
        if ($LASTEXITCODE -ne 0) { throw 'DxUi source restore failed. Check Git and network access to the public repository and retry.' }
        & git -C $stage sparse-checkout set --no-cone @($script:RedPrismDxUiSparsePatterns)
        if ($LASTEXITCODE -ne 0) { throw 'The DxUi sparse checkout could not be configured.' }
        & git -C $stage -c core.longpaths=true checkout --detach $Commit
        if ($LASTEXITCODE -ne 0) { throw 'The exact DxUi source pin could not be checked out.' }
        & git -C $stage remote set-url origin "$Repository.git"
        if ($LASTEXITCODE -ne 0) { throw 'Could not record the canonical DxUi origin.' }
        $head = & git -C $stage rev-parse HEAD
        if ($LASTEXITCODE -ne 0 -or $head -cne $Commit) { throw 'The staged DxUi checkout has a different commit.' }
        $dirty = & git -C $stage status --porcelain --untracked-files=normal
        if ($LASTEXITCODE -ne 0 -or $dirty) { throw 'The staged DxUi checkout is incomplete or dirty.' }

        for ($attempt = 1; ; $attempt++) {
            try {
                [IO.Directory]::Move((Assert-RedPrismDxUiRestorePath $stage), (Assert-RedPrismDxUiRestorePath $target))
                $stage = $null
                break
            } catch [IO.IOException] {
                # The caller validates a checkout published by another restore.
                if (Test-Path -LiteralPath $target -PathType Container) { break }
                if ($attempt -ge 10 -or ($_.Exception.GetBaseException().HResult -band 0xffff) -notin @(32, 33)) { throw }
                Start-Sleep -Milliseconds 100
            }
        }
    } finally {
        if ($stage -and (Test-Path -LiteralPath $stage)) {
            try { Remove-Item -LiteralPath (Assert-RedPrismDxUiRestorePath $stage) -Recurse -Force -ErrorAction Stop }
            catch { Write-Warning "Could not remove the owned DxUi stage '$stage'. $($_.Exception.Message)" }
        }
    }
    return $Destination
}

function Write-RedPrismDxUiRestoreText([string] $Path, [string] $Text) {
    $target = Assert-RedPrismDxUiRestorePath $Path
    if ([IO.File]::Exists($target) -and [IO.File]::ReadAllText($target) -ceq $Text) { return }
    $stage = Join-Path (Split-Path -Parent $target) ([IO.Path]::GetRandomFileName())
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes($Text)
    $stream = [IO.File]::Open($stage, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try {
        try { $stream.Write($bytes, 0, $bytes.Length); $stream.Flush($true) }
        finally { $stream.Dispose() }
        for ($attempt = 1; ; $attempt++) {
            $target = Assert-RedPrismDxUiRestorePath $target
            try {
                if ([IO.File]::Exists($target)) { [IO.File]::Replace($stage, $target, [NullString]::Value) }
                else { [IO.File]::Move($stage, $target) }
                $stage = $null
                break
            } catch [IO.IOException] {
                if ($attempt -ge 10 -or ($_.Exception.GetBaseException().HResult -band 0xffff) -notin @(2, 32, 33, 80, 183)) { throw }
                Start-Sleep -Milliseconds 100
            }
        }
    } finally { if ($stage) { [IO.File]::Delete((Assert-RedPrismDxUiRestorePath $stage)) } }
}

Export-ModuleMember -Function Get-RedPrismDxUiSparsePatterns, Restore-RedPrismDxUiSource, Write-RedPrismDxUiRestoreText

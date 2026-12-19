<#
.SYNOPSIS
Checks the package notice projection, archive paths and source hashes without building the application.
#>
#Requires -Version 7.4
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repository = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Import-Module (Join-Path $repository 'Build/PackageNotices.psm1') -Force
$fixture = Join-Path $repository ('.build/package-notice-controls/' + [guid]::NewGuid().ToString('N'))
$name = 'RedPrism-0.1.1-x64'
$stage = Join-Path $fixture $name
$expected = Write-RedPrismPackageNoticeIndex -Repository $repository -Stage $stage
$lucideNotice = 'ThirdPartyNotices/lucide.txt'
$lucideLicense = Join-Path $repository 'ThirdParty/Lucide/LICENSE'
if ($expected[$lucideNotice] -cne (Get-FileHash -LiteralPath $lucideLicense -Algorithm SHA256).Hash) {
    throw "The notice index must bind $lucideNotice to the exact Lucide license."
}
$sdkNoticeRoot = Join-Path $stage 'ThirdPartyNotices/DxUiSdk'
[void][IO.Directory]::CreateDirectory($sdkNoticeRoot)
$fixtureNotice = Join-Path $sdkNoticeRoot 'components.md'

function Assert-PackageNoticeRefusal {
    param([string] $Archive, [string] $Message)
    try {
        Assert-RedPrismPackageNoticeArchive -ZipPath $Archive -PackageName $name -ExpectedHashes $expected
    } catch {
        if ($_.Exception.Message -like $Message) {
            Write-Host "PASS package-notices.refused $($_.Exception.Message)"
            return
        }
        throw
    }
    throw "Accepted an invalid package: $Archive"
}

$validNotice = '[Sibling license](../lucide.txt) [External](https://example.invalid/license) [Local heading](#heading)'
[IO.File]::WriteAllText($fixtureNotice, $validNotice)
$valid = Join-Path $fixture 'valid.zip'
Compress-Archive -LiteralPath $stage -DestinationPath $valid
Assert-RedPrismPackageNoticeArchive -ZipPath $valid -PackageName $name -ExpectedHashes $expected
Write-Host 'PASS package-notices.projected root index, source bytes and nested catalog links'

$missingLucide = Join-Path $fixture 'missing-lucide.zip'
Copy-Item -LiteralPath $valid -Destination $missingLucide
$archive = [IO.Compression.ZipFile]::Open($missingLucide, [IO.Compression.ZipArchiveMode]::Update)
try {
    $archive.GetEntry("$name/$lucideNotice").Delete()
} finally {
    $archive.Dispose()
}
Assert-PackageNoticeRefusal -Archive $missingLucide -Message "The package is missing notice material $lucideNotice."

[IO.File]::WriteAllText($fixtureNotice, '[Missing license](../missing-license.txt)')
$broken = Join-Path $fixture 'broken-link.zip'
Compress-Archive -LiteralPath $stage -DestinationPath $broken
Assert-PackageNoticeRefusal -Archive $broken -Message '*unresolved relative link: ../missing-license.txt'

[IO.File]::WriteAllText($fixtureNotice, $validNotice)
[IO.File]::AppendAllText((Join-Path $stage 'Dependencies/DxUi.lock.json'), [Environment]::NewLine)
$wrongBytes = Join-Path $fixture 'wrong-bytes.zip'
Compress-Archive -LiteralPath $stage -DestinationPath $wrongBytes
Assert-PackageNoticeRefusal -Archive $wrongBytes -Message '*Dependencies/DxUi.lock.json differs from its source.'

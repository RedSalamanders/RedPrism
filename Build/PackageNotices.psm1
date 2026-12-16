Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$script:noticeLinkPattern = '\[(?<label>[^\]\r\n]+)\]\((?<target>[^\s)]+)\)'

function Convert-RedPrismPackageNoticeLinks {
    param(
        [Parameter(Mandatory)][string] $Text,
        [Parameter(Mandatory)][System.Collections.IDictionary] $LocalLinks,
        [string] $SourceRoot = ''
    )
    [regex]::Replace($Text, $script:noticeLinkPattern, [Text.RegularExpressions.MatchEvaluator]{
        param($match)
        $target = $match.Groups['target'].Value
        if ($target -match '^(?:[a-zA-Z][a-zA-Z0-9+.-]*:|#)') {
            return $match.Value
        }
        if ($LocalLinks.Contains($target)) {
            $target = $LocalLinks[$target]
        } elseif ($SourceRoot) {
            $target = "$SourceRoot/$target"
        }
        return "[$($match.Groups['label'].Value)]($target)"
    })
}

function Write-RedPrismPackageNoticeIndex {
    param(
        [Parameter(Mandatory)][string] $Repository,
        [Parameter(Mandatory)][string] $Stage
    )
    $files = [ordered]@{
        'LICENSE.txt'                          = 'LICENSE.txt'
        'vcpkg.json'                           = 'vcpkg.json'
        'Dependencies/DxUi.lock.json'           = 'Dependencies/DxUi.lock.json'
        'Dependencies/Lucide.lock.json'         = 'Dependencies/Lucide.lock.json'
        'Dependencies/RedMonitor.lock.json'     = 'Dependencies/RedMonitor.lock.json'
        'ThirdParty/Notices/InheritedCode.txt'  = 'ThirdPartyNotices/inherited-code.txt'
        'ThirdParty/RedMonitor/LICENSE.txt'     = 'ThirdPartyNotices/redmonitor.txt'
        'ThirdParty/Lucide/LICENSE'             = 'ThirdPartyNotices/lucide.txt'
        'Common/BoundedClipper/LICENSE'         = 'ThirdPartyNotices/clipper2-fork.txt'
    }
    $hashes = [ordered]@{}
    [void][IO.Directory]::CreateDirectory((Join-Path $Stage 'Dependencies'))
    [void][IO.Directory]::CreateDirectory((Join-Path $Stage 'ThirdPartyNotices'))
    foreach ($file in $files.GetEnumerator()) {
        $source = Join-Path $Repository $file.Key
        $target = Join-Path $Stage $file.Value
        Copy-Item -LiteralPath $source -Destination $target
        $hashes[$file.Value] = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash
    }

    $index = 'THIRD-PARTY-NOTICES.md'
    $notice = Convert-RedPrismPackageNoticeLinks -Text ([IO.File]::ReadAllText((Join-Path $Repository $index))) -LocalLinks $files
    $indexPath = Join-Path $Stage $index
    [IO.File]::WriteAllText($indexPath, $notice)
    $hashes[$index] = (Get-FileHash -LiteralPath $indexPath -Algorithm SHA256).Hash
    return $hashes
}

function Assert-RedPrismPackageNoticeArchive {
    param(
        [Parameter(Mandatory)][string] $ZipPath,
        [Parameter(Mandatory)][string] $PackageName,
        [Parameter(Mandatory)][System.Collections.IDictionary] $ExpectedHashes
    )
    $archive = [IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        foreach ($file in $ExpectedHashes.GetEnumerator()) {
            $entry = $archive.GetEntry("$PackageName/$($file.Key)")
            if ($null -eq $entry) {
                throw "The package is missing notice material $($file.Key)."
            }
            $stream = $entry.Open()
            try {
                if ((Get-FileHash -InputStream $stream -Algorithm SHA256).Hash -cne $file.Value) {
                    throw "Packaged notice material $($file.Key) differs from its source."
                }
            } finally {
                $stream.Dispose()
            }
        }

        # A synthetic URI normalizes relative paths against their own Markdown entry.
        $archiveBase = [Uri]::new('https://package.invalid/')
        $documents = $archive.Entries | Where-Object {
            $_.FullName -ceq "$PackageName/THIRD-PARTY-NOTICES.md" -or
                $_.FullName -clike "$PackageName/ThirdPartyNotices/*.md"
        }
        foreach ($document in $documents) {
            $reader = [IO.StreamReader]::new($document.Open())
            try {
                $links = [regex]::Matches($reader.ReadToEnd(), $script:noticeLinkPattern)
            } finally {
                $reader.Dispose()
            }
            $documentUri = [Uri]::new($archiveBase, $document.FullName)
            foreach ($link in $links) {
                $target = $link.Groups['target'].Value
                if ($target -match '^[a-zA-Z][a-zA-Z0-9+.-]*:') {
                    continue
                }
                $targetUri = [Uri]::new($documentUri, $target)
                $path = [Uri]::UnescapeDataString($targetUri.AbsolutePath).TrimStart('/')
                if ($targetUri.Host -cne $archiveBase.Host -or
                    -not $path.StartsWith("$PackageName/", [StringComparison]::Ordinal) -or
                    $null -eq $archive.GetEntry($path)) {
                    throw "Packaged notice $($document.FullName) has an unresolved relative link: $target"
                }
            }
        }
    } finally {
        $archive.Dispose()
    }
}

Export-ModuleMember -Function Convert-RedPrismPackageNoticeLinks, Write-RedPrismPackageNoticeIndex, Assert-RedPrismPackageNoticeArchive

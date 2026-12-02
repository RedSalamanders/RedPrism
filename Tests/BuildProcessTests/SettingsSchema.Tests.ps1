# Authoring schema accepts the current and legacy data model. Native I/O verifies the permissive JSON5 reader.
[CmdletBinding()]param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$schema = Join-Path $PSScriptRoot '../../Specs/SettingsStore.schema.json'
$checks = @(
    @{ Name = 'active'; Accept = $true; Json = '{"schema":1,"theme":"dark","language":"de-DE","sampleRing":true,"jpegQuality":0.8,"layersPanelWidth":240,"window":{"x":-20,"y":50,"width":200,"height":150,"maximized":false},"shortcuts":[{"commandId":"cmd/file/save","ctrl":true,"vk":"f01"},{"commandId":"cmd/tool/brush","keyPosition":"bracketLEFT"}]}' },
    @{ Name = 'legacy-minimal'; Accept = $true; Json = '{"schema":1,"sampleRing":false,"vendor":{"feature":null}}' },
    @{ Name = 'future-extensions'; Accept = $true; Json = '{"schema":7,"window":{"x":1,"y":2,"width":400,"height":300,"vendorScale":2},"shortcuts":[{"commandId":"cmd/edit/invert","vk":"VK_e7","flags":["future"]}],"future":{"arrays":[1,2]}}' },
    @{ Name = 'long-locale'; Accept = $true; Json = ('{"schema":1,"language":"en-x-' + ('a' * 79) + '"}') },
    @{ Name = 'invalid-schema'; Accept = $false; Json = '{"schema":2147483648}' },
    @{ Name = 'invalid-panel'; Accept = $false; Json = '{"schema":1,"layersPanelWidth":90}' },
    @{ Name = 'invalid-locale'; Accept = $false; Json = '{"schema":1,"language":"en--US"}' },
    @{ Name = 'invalid-placement'; Accept = $false; Json = '{"schema":1,"window":{"x":0,"y":0,"width":199,"height":150}}' },
    @{ Name = 'ambiguous-chord'; Accept = $false; Json = '{"schema":1,"shortcuts":[{"commandId":"cmd/edit/invert","vk":"X","keyPosition":"bracketLeft"}]}' },
    @{ Name = 'invalid-chord'; Accept = $false; Json = '{"schema":1,"shortcuts":[{"commandId":"cmd/edit/invert","vk":"F25"}]}' }
)
foreach ($check in $checks) {
    $result = Test-Json -Json $check.Json -SchemaFile $schema -ErrorAction SilentlyContinue
    if ([bool]$result -ne $check.Accept) { throw "Settings schema fixture $($check.Name) disagrees with authoring contract." }
    Write-Host "PASS settings-schema.$($check.Name)"
}

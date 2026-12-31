# Run with Windows PowerShell after building x64 Debug with TouchDroidHostSmoke=true.
# This test needs an interactive, unlocked desktop and development deployment.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Split-Path -Parent $PSScriptRoot
$name = 'TouchDroid.Phase04.Preview228'
if (Get-AppxPackage -Name $name) { throw 'The test identity is already in use.' }

$packages = Join-Path $root 'TouchDroid\TouchDroid (Package)\AppPackages'
$msix = Get-ChildItem -LiteralPath $packages -Recurse -Filter '*_x64_Debug.msix' |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (!$msix) { throw 'Missing x64 Debug package.' }
$layout = Join-Path $root "artifacts\host-smoke-$([guid]::NewGuid())"
New-Item -ItemType Directory -Path $layout | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($msix.FullName)
try {
    foreach ($entry in $zip.Entries) {
        if ($entry.FullName -notmatch '^(Images/)?[\w. -]+\.(png|dll|exe|xbf|winmd|pri)$|^AppxManifest\.xml$') { continue }
        $target = Join-Path $layout $entry.FullName
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target) | Out-Null
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target)
    }
} finally {
    $zip.Dispose()
}

$binary = [IO.File]::ReadAllBytes((Join-Path $layout 'TouchDroid.exe'))
if (![Text.Encoding]::ASCII.GetString($binary).Contains('WTS registered and initially unlocked')) {
    throw 'Build with TouchDroidHostSmoke=true before running this test.'
}

# Only the test identity, label and phone product ID differ from the built layout.
$manifest = Join-Path $layout 'AppxManifest.xml'
[xml]$xml = Get-Content -LiteralPath $manifest -Raw
$xml.Package.Identity.Name = $name
$xml.Package.Properties.DisplayName = 'TouchDroid host test'
$xml.Package.Applications.Application.VisualElements.DisplayName = 'TouchDroid host test'
$xml.Package.PhoneIdentity.PhoneProductId = [guid]::NewGuid().ToString()
$xml.Save($manifest)
Add-AppxPackage -Register $manifest
$pkg = Get-AppxPackage -Name $name
if (!$pkg -or $pkg.InstallLocation -ne $layout) { throw 'Unexpected test registration.' }
try {
    foreach ($report in 'first-run.txt','host-smoke.txt') {
        $log = Join-Path $env:LOCALAPPDATA "Packages\$($pkg.PackageFamilyName)\LocalState\$report"
        if (Test-Path -LiteralPath $log) { throw 'Stale smoke test record.' }
        Start-Process -FilePath explorer.exe -WindowStyle Hidden -ArgumentList "shell:AppsFolder\$($pkg.PackageFamilyName)!App"
        $deadline = [DateTime]::UtcNow.AddSeconds(30)
        do {
            Start-Sleep -Milliseconds 250
            $running = Get-Process -Name TouchDroid -ErrorAction SilentlyContinue |
                Where-Object Path -eq (Join-Path $layout 'TouchDroid.exe')
        } until (((Test-Path -LiteralPath $log) -and !$running) -or [DateTime]::UtcNow -gt $deadline)
        if ($running) { throw 'The preview did not exit. Check that TouchDroidHostSmoke was enabled.' }
        $lines = @(Get-Content -LiteralPath $log)
        $lines | Tee-Object -Append -FilePath (Join-Path $layout 'result.txt')
        $expected = if ($report -eq 'first-run.txt') { 16 } else { 22 }
        if ($lines.Count -ne $expected -or ($lines -notmatch '^PASS ')) { throw 'Host smoke checks failed.' }
    }
    Write-Output 'PASS no remaining test process'
} finally {
    if ($pkg.InstallLocation -eq $layout) {
        Remove-AppxPackage -Package $pkg.PackageFullName
    }
}

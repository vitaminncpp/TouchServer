# Inspect the x64 Debug package without registering the ordinary receiver.
[CmdletBinding()]
param([switch]$HostSmoke)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$packages = Join-Path $root 'TouchDroid\TouchDroid (Package)\AppPackages'
$package = Get-ChildItem -LiteralPath $packages -Recurse -Filter '*_x64_Debug.msix' |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (!$package) { throw 'Missing x64 Debug package.' }
$binary = Join-Path $root 'x64\Debug\TouchDroid\TouchDroid.exe'
[xml]$source = Get-Content -LiteralPath (Join-Path $root 'TouchDroid\TouchDroid (Package)\Package.appxmanifest') -Raw
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [IO.Compression.ZipFile]::OpenRead($package.FullName)
try {
    $reader = [IO.StreamReader]::new($archive.GetEntry('AppxManifest.xml').Open())
    try { [xml]$manifest = $reader.ReadToEnd() } finally { $reader.Dispose() }
    $id = $manifest.Package.Identity
    if ($id.Name -ne $source.Package.Identity.Name -or $id.Version -ne $source.Package.Identity.Version -or
        $id.ProcessorArchitecture -ne 'x64') { throw 'Unexpected identity, version or architecture.' }

    $stream = $archive.GetEntry('TouchDroid.exe').Open()
    try { $hash = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash } finally { $stream.Dispose() }
    if ($hash -ne (Get-FileHash -LiteralPath $binary).Hash) { throw 'Packaged executable differs from build.' }
    $marker = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($binary)).Contains('WTS registered and initially unlocked')
    if ($marker -ne $HostSmoke.IsPresent) { throw 'Unexpected smoke instrumentation setting.' }

    # XBF and PRI strings may start at odd byte offsets. Check both UTF-16 alignments and ASCII.
    $forbidden = 'RestoreSample|NetworkChoice|SimulatedResponse|Simulate Wi-Fi|Pixel 9 Pro|No pointer events are sent'
    if (!$HostSmoke) { $forbidden += '|PreviewMask|Synthetic tablet|192\.0\.2\.24|2001:db8::24|TouchDroid\.Phase04\.Preview228' }
    foreach ($file in 'MainWindow.xbf','App.xbf','resources.pri','TouchDroid.exe') {
        $entry = $archive.GetEntry($file)
        $reader = [IO.BinaryReader]::new($entry.Open())
        try { $bytes = $reader.ReadBytes([int]$entry.Length) } finally { $reader.Dispose() }
        if ([Text.Encoding]::ASCII.GetString($bytes) -match $forbidden -or
            [Text.Encoding]::Unicode.GetString($bytes) -match $forbidden -or
            [Text.Encoding]::Unicode.GetString($bytes,1,$bytes.Length-1) -match $forbidden) {
            throw "Unexpected preview content in $file"
        }
    }
    $notices = @($archive.Entries | Where-Object { $_.FullName -like 'Notices/*.txt' })
    if ($notices.Count -lt 7) { throw 'Missing third-party notices.' }
    "PASS $($id.Name) $($id.Version) x64 Debug, smoke=$marker, signed=$([bool]$archive.GetEntry('AppxSignature.p7x')), notices=$($notices.Count)"
    "Executable SHA-256 $hash"
    "Package SHA-256 $((Get-FileHash -LiteralPath $package.FullName).Hash)"
} finally {
    $archive.Dispose()
}

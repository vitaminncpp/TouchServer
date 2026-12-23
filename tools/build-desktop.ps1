[CmdletBinding()]
param(
    [ValidateSet('x64', 'x86', 'ARM64')][string] $Platform = 'x64',
    [ValidateSet('Debug', 'Release')][string] $Configuration = 'Debug',
    [ValidateSet('All','Package','Native','Transport','Qualification','Protocol')][string] $Job = 'All',
    [string] $RestoreConfigFile,
    [switch] $RequireExecution,
    [switch] $SaveTestCards,
    [switch] $Fresh
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root "artifacts\$Platform-$Configuration"
$diagnostics = Join-Path $output "diagnostics-$Job"
New-Item -ItemType Directory -Path $diagnostics -Force | Out-Null
$report = Join-Path $diagnostics 'result.txt'
"Target $Platform $Configuration $Job" | Set-Content -LiteralPath $report

function Invoke-DesktopStep {
    param([string] $Step, [string] $Executable, [string[]] $Arguments)
    # Keep raw tool output local. The CI artifact contains only fixed labels and codes.
    $log = Join-Path $output "$Step.log"
    Write-Host "Running $Step"
    "$Step started" | Add-Content -LiteralPath $report
    & $Executable @Arguments *> $log
    $result = $LASTEXITCODE
    "$Step exit $result" | Add-Content -LiteralPath $report
    if ($result -ne 0) {
        $codes = Select-String -LiteralPath $log -Pattern '\b(?:C|MSB|APPX|NU|LNK|PRI)\d{4,5}\b' -AllMatches |
            ForEach-Object { $_.Matches.Value } | Sort-Object -Unique
        if ($codes) { $codes | Add-Content -LiteralPath $report }
        throw "$Step failed ($result). Inspect $Step.log locally."
    }
}

$installer = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $installer -latest -products '*' -version '[18.0,19.0)' -requires Microsoft.Component.MSBuild -property installationPath
if (!$vs) { throw 'Install Visual Studio 2026 with C++ and MSBuild.' }
$cmakeDir = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$cmake = Join-Path $cmakeDir 'cmake.exe'
# Keep the network-dependent qualification separate from All and normal native CI.
if ($SaveTestCards -and $Job -ne 'Qualification') { throw 'Use -SaveTestCards with -Job Qualification.' }
if ($Job -ne 'Package') {
    $arch = if ($Platform -eq 'x86') { 'Win32' } else { $Platform }
    $source = $root
    $build = Join-Path $output 'native'
    $prefix = ''
    $options = @('-DBUILD_TESTING=ON')
    $buildOptions = @()
    switch ($Job) {
        'Transport' {
            $source = Join-Path $root 'native/windows'
            $build = Join-Path $root "artifacts/listener-$arch"
            $prefix = 'quic-'
            $options = @('-DTD_NETWORK_TESTS=ON')
        }
        { $_ -in 'Qualification','Protocol' } {
            $source = Join-Path $root 'tests/qualification'
            $build = Join-Path $root "artifacts/e-$arch"
            $prefix = $Job.ToLowerInvariant() + '-'
            $options = @("-DTD_PROTOCOL_ONLY=$([int]($Job -eq 'Protocol'))")
            if ($Job -eq 'Qualification') { $options += "-DTD_SAVE_TEST_CARDS=$([int]$SaveTestCards.IsPresent)" }
            $buildOptions = @('--parallel', '4')
        }
    }
    $configure = @('-S', $source, '-B', $build, '-G', 'Visual Studio 18 2026', '-A', $arch) + $options
    if ($Fresh) { $configure += '--fresh' }
    Invoke-DesktopStep "${prefix}configure" $cmake $configure
    Invoke-DesktopStep "${prefix}compile" $cmake (@('--build', $build, '--config', $Configuration) + $buildOptions)
    if ($Platform -eq 'ARM64' -and [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'Arm64') {
        'ARM64 cross-build only. Run tests on ARM64.' | Tee-Object -FilePath $report -Append
        if ($RequireExecution) { throw 'Native ARM64 execution required.' }
    } else {
        Invoke-DesktopStep "${prefix}tests" (Join-Path $cmakeDir 'ctest.exe') @('--test-dir', $build, '-C', $Configuration, '--no-tests=error', '--output-on-failure')
        Get-Content (Join-Path $output "${prefix}tests.log") -Tail 4
    }
}
if ($Job -eq 'Qualification') {
    # This separate development-only provider test runs on the Rust host.
    $cargo = (Get-Command cargo.exe -ErrorAction Stop).Source
    $pinArgs = @('test', '--locked', '--manifest-path', (Join-Path $source 'Cargo.toml'),
                 '--target-dir', (Join-Path $root 'artifacts/pin'))
    if ($Configuration -eq 'Release') { $pinArgs += '--release' }
    Invoke-DesktopStep 'pin-host' $cargo $pinArgs
    Get-Content (Join-Path $output 'pin-host.log') -Tail 3
}
if ($Job -in 'All', 'Package') {
    $msbuild = Join-Path $vs 'MSBuild\Current\Bin\amd64\MSBuild.exe'
    # Serialize the .wapproj and .vcxproj, which share generated XAML and PDB files.
    $options = @((Join-Path $root 'TouchDroid.slnx'), '/restore', '/p:RestorePackagesConfig=true',
        "/p:Platform=$Platform", "/p:Configuration=$Configuration", '/m:1', '/nr:false',
        '/p:GenerateAppxPackageOnBuild=true', '/p:AppxBundle=Never',
        '/p:UapAppxPackageBuildMode=SideloadOnly', '/v:minimal', '/nologo')
    if ($RestoreConfigFile) { $options += "/p:RestoreConfigFile=$((Resolve-Path -LiteralPath $RestoreConfigFile).Path)" }
    Invoke-DesktopStep 'package' $msbuild $options
}
Write-Host "Completed $Job ($Platform $Configuration)"

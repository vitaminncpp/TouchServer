[CmdletBinding()]
param(
    [ValidateSet('x64', 'x86', 'ARM64')][string] $Platform = 'x64',
    [ValidateSet('Debug', 'Release')][string] $Configuration = 'Debug',
    [ValidateSet('All','Package','Native')][string] $Job = 'All',
    [string] $RestoreConfigFile,
    [switch] $RequireExecution,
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
$build = Join-Path $output 'native'
if ($Job -ne 'Package') {
    $arch = if ($Platform -eq 'x86') { 'Win32' } else { $Platform }
    $configure = @('-S', $root, '-B', $build, '-G', 'Visual Studio 18 2026', '-A', $arch, '-DBUILD_TESTING=ON')
    if ($Fresh) { $configure += '--fresh' }
    Invoke-DesktopStep 'configure' $cmake $configure
    Invoke-DesktopStep 'compile' $cmake @('--build', $build, '--config', $Configuration)
    if ($Platform -eq 'ARM64' -and [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'Arm64') {
        'ARM64 cross-build only. Run tests on ARM64.' | Tee-Object -FilePath $report -Append
        if ($RequireExecution) { throw 'Native ARM64 execution required.' }
    } else {
        Invoke-DesktopStep 'tests' (Join-Path $cmakeDir 'ctest.exe') @('--test-dir', $build, '-C', $Configuration, '--no-tests=error', '--output-on-failure')
        Get-Content (Join-Path $output 'tests.log') -Tail 4
    }
}
if ($Job -ne 'Native') {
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

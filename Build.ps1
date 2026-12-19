[CmdletBinding()]
param(
    [string]$Disc,
    [string]$Elf,
    [string]$Output = (Join-Path $env:USERPROFILE 'Games\MCLA-Native'),
    [string]$Work,
    [string]$Cache,
    [string]$Python,
    [ValidateRange(1,128)][int]$Jobs = [Math]::Min(12,[Environment]::ProcessorCount),
    [switch]$Offline,
    [switch]$Regenerate,
    [switch]$PrepareOnly,
    [switch]$SkipTests
)
$ErrorActionPreference = 'Stop'
if (!$Work) { $Work = Join-Path $env:LOCALAPPDATA 'MCLA-Builder\work' }
if (!$Cache) { $Cache = Join-Path $env:LOCALAPPDATA 'MCLA-Builder\cache' }
function AbsoluteBuildPath([string]$Value) {
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Value)
}
function SelectBuildFile([string]$Title,[string]$Filter) {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = [System.Windows.Forms.OpenFileDialog]::new()
    try {
        $dialog.Title = $Title
        $dialog.Filter = $Filter
        $dialog.CheckFileExists = $true
        $dialog.RestoreDirectory = $true
        if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { throw 'File selection cancelled.' }
        return $dialog.FileName
    } finally { $dialog.Dispose() }
}
$Work = AbsoluteBuildPath $Work
$Cache = AbsoluteBuildPath $Cache
$Output = AbsoluteBuildPath $Output
$source = [IO.Path]::GetFullPath($PSScriptRoot).TrimEnd('\') + '\'
foreach ($path in $Work,$Cache,$Output) {
    if (($path.TrimEnd('\') + '\').StartsWith($source,[StringComparison]::OrdinalIgnoreCase)) {
        throw 'Keep work, cache and output outside the public source tree.'
    }
}
if (!$Disc) {
    Write-Host "Private installation directory  $Output"
    Write-Host 'Only the US Complete Edition BLUS30442 revision 01.06 is supported.'
    $Disc = SelectBuildFile 'Select your disc ISO or PS3_GAME\USRDIR\EBOOT.BIN' 'Supported input|*.iso;EBOOT.BIN'
    if (!$Elf -and !(Test-Path -LiteralPath "$Work\input\EBOOT.ELF")) {
        $Elf = SelectBuildFile 'Select your existing EBOOT.ELF for BLUS30442 01.06' 'ELF executable|*.elf'
    }
}
$Disc = AbsoluteBuildPath $Disc
if ($Elf) { $Elf = AbsoluteBuildPath $Elf }
if ($Python) { $Python = (Get-Command -Name $Python -CommandType Application -ErrorAction Stop).Source }
$env:TEMP = $env:TMP = $env:TMPDIR = Join-Path $Work 'temp'
[IO.Directory]::CreateDirectory($env:TEMP) | Out-Null
$env:XDG_CACHE_HOME = $Cache
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:PYTHONUTF8 = '1'
$env:PYTHONPYCACHEPREFIX = Join-Path $Work 'pycache'
$env:VSCMD_SKIP_SENDTELEMETRY = '1'
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
Push-Location -LiteralPath $Work
try {
    if (!$Python) {
        if (Get-Command py.exe -ErrorAction SilentlyContinue) {
            $Python = & py.exe -3 -B -c 'import sys; print(sys.executable)'
        } else { $Python = (Get-Command python.exe -ErrorAction Stop).Source }
    }
    if (!$Python) { throw '64-bit Python 3.11 or newer is required.' }
    if (!$PrepareOnly) { . (Join-Path $PSScriptRoot 'tools\VS.ps1') }
    $options = @('-B', (Join-Path $PSScriptRoot 'tools\build.py'), '--disc', $Disc,
                 '--work', $Work, '--output', $Output, '--cache', $Cache, '--jobs', $Jobs)
    if ($Elf) { $options += @('--elf',$Elf) }
    if ($Offline) { $options += '--offline' }
    if ($Regenerate) { $options += '--regenerate' }
    if ($PrepareOnly) { $options += '--prepare-only' }
    if ($SkipTests) { $options += '--skip-tests' }
    & $Python @options
    if ($LASTEXITCODE) { throw "Builder failed with exit code $LASTEXITCODE" }
} finally {
    Pop-Location
}

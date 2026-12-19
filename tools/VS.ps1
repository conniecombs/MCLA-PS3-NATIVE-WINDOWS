# Import only this process's x64 compiler environment.
$ErrorActionPreference = 'Stop'
$locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $locator)) { throw 'Visual Studio 2022 or later with Desktop development with C++ is required.' }
$vs = & $locator -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Missing Visual C++ toolchain.' }
$setup = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$lines = & $env:ComSpec /d /c ('call "' + $setup + '" >nul && set')
if ($LASTEXITCODE) { throw 'Could not load the x64 compiler environment.' }
foreach ($line in $lines) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process') }
}
$toolRoot = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$env:Path = "$vs\VC\Tools\Llvm\x64\bin;$toolRoot\CMake\bin;$toolRoot\Ninja;$env:Path"
foreach ($name in 'clang-cl.exe','cmake.exe','ninja.exe') { Get-Command $name -ErrorAction Stop | Out-Null }

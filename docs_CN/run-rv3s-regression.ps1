param(
    [string]$BuildDir = "$PSScriptRoot\..\build-windows",
    [string]$QtRoot = $env:QTDIR,
    [string]$CMake
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (!$QtRoot) { $QtRoot = 'D:\Qt\6.9.3\msvc2022_64' }
if (!(Test-Path -LiteralPath "$QtRoot\bin\Qt6Test.dll")) {
    throw "Qt6Test.dll not found. Specify -QtRoot with the Qt MSVC x64 directory."
}

if (!$CMake) {
    $CMake = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (!$CMake -and (Test-Path -LiteralPath $vswhere)) {
        $CMake = & $vswhere -latest -products '*' -version '[17,18)' -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    }
    if (!$CMake) { throw 'CMake not found. Specify -CMake with the path to cmake.exe.' }
}

& $CMake -S $root -B $BuildDir -G 'Visual Studio 17 2022' -A x64 "-DCMAKE_PREFIX_PATH=$QtRoot" -DRIPES_BUILD_TESTS=ON
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
# Ripes embeds the layout resources, so build it alongside the test executable.
& $CMake --build $BuildDir --config Release --target Ripes tst_rv3s --parallel 4
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$build = (Resolve-Path -LiteralPath $BuildDir).Path
$log = Join-Path $build 'rv3s-test.txt'
$oldPath = $env:Path
$oldPlatform = $env:QT_QPA_PLATFORM
try {
    $env:Path = "$QtRoot\bin;$oldPath"
    $env:QT_QPA_PLATFORM = 'offscreen'
    # Qt Test may not print to the Windows console. Wait for its log instead.
    if (Test-Path -LiteralPath $log -PathType Leaf) { Clear-Content -LiteralPath $log }
    $test = Start-Process -FilePath "$build\test\Release\tst_rv3s.exe" `
        -ArgumentList ('-o "{0},txt"' -f $log) -WindowStyle Hidden -Wait -PassThru
    if (!(Test-Path -LiteralPath $log) -or !(Get-Item -LiteralPath $log).Length) {
        throw "No Qt Test output. Process exit code: $($test.ExitCode)"
    }
    Get-Content -LiteralPath $log -Encoding UTF8
    exit $test.ExitCode
} finally {
    $env:Path = $oldPath
    $env:QT_QPA_PLATFORM = $oldPlatform
}

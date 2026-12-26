param([switch]$Test)

$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

function Get-TextHash([string]$Text) {
    $hash = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($hash.ComputeHash([Text.Encoding]::UTF8.GetBytes($Text))).Replace('-', '') }
    finally { $hash.Dispose() }
}

function Find-BuildTool([string]$Name, [string[]]$LocalPaths) {
    $command = Get-Command "$Name.exe" -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    foreach ($path in $LocalPaths) {
        if (Test-Path -LiteralPath $path -PathType Leaf) { return (Resolve-Path -LiteralPath $path).Path }
    }
    throw "$Name.exe was not found. See the build prerequisites in README.md."
}

function Invoke-BuildTool([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $Tool) failed (exit $LASTEXITCODE)." }
}

function Publish-Executable([string]$Candidate, [string]$Destination) {
    if ((Test-Path -LiteralPath $Destination) -and
        ((Get-FileHash -LiteralPath $Candidate).Hash -eq (Get-FileHash -LiteralPath $Destination).Hash)) {
        Write-Host 'Executable up to date.' -ForegroundColor Green
        return
    }

    $pending = Join-Path $PSScriptRoot 'build/lfhft.pending.exe'
    [IO.File]::Copy($Candidate, $pending, $true)
    try {
        if (Test-Path -LiteralPath $Destination) {
            $backup = $Destination + '.backup-' + [guid]::NewGuid().ToString('N')
            [IO.File]::Replace($pending, $Destination, $backup)
            Remove-Item -LiteralPath $backup -ErrorAction SilentlyContinue
        } else {
            [IO.File]::Move($pending, $Destination)
        }
    } catch {
        throw "Cannot replace build/lfhft.exe. Close any running LF/HFT instance and run build.cmd again. The linked executable is retained at $pending. $($_.Exception.Message)"
    }
    Write-Host 'Published build/lfhft.exe.' -ForegroundColor Green
}

$mutex = [Threading.Mutex]::new($false, 'Local\LFHFT_BUILD_' + (Get-TextHash $PSScriptRoot.ToLowerInvariant()))
$locked = $false
$timer = [Diagnostics.Stopwatch]::StartNew()

try {
    try { $locked = $mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $locked = $true }
    if (!$locked) { throw 'Another LF/HFT build is already running. Wait for it to finish.' }

    $portableCmake = @('build/tools/cmake/bin/cmake.exe')
    if (Test-Path -LiteralPath 'build/tools') {
        $portableCmake += @(Get-ChildItem -LiteralPath 'build/tools' -Directory -Filter 'cmake-*-windows-*' |
            ForEach-Object { Join-Path $_.FullName 'bin/cmake.exe' })
    }
    $cmake = Find-BuildTool 'cmake' $portableCmake
    $ninja = Find-BuildTool 'ninja' @('build/tools/ninja/ninja.exe')
    $compiler = Find-BuildTool 'g++' @()

    Write-Host 'LF/HFT | CMake + Ninja' -ForegroundColor Cyan
    Write-Host "Compiler: $compiler"
    $configureArguments = @('--preset', 'windows-gcc', "-DCMAKE_CXX_COMPILER=$compiler", "-DCMAKE_MAKE_PROGRAM=$ninja")
    $buildArguments = @('--build', '--preset', 'windows-gcc', '--target', 'lfhft')
    if ($Test) {
        $node = Find-BuildTool 'node' @()
        $configureArguments += "-DNODE_EXECUTABLE=$node"
        $buildArguments += 'native-test'
    }
    if (!$env:CMAKE_BUILD_PARALLEL_LEVEL) { $buildArguments += @('--parallel', '2') }

    Write-Host '[1/2] Configure' -ForegroundColor Cyan
    Invoke-BuildTool $cmake $configureArguments
    Write-Host '[2/2] Build' -ForegroundColor Cyan
    Invoke-BuildTool $cmake $buildArguments
    Publish-Executable (Join-Path $PSScriptRoot 'build/cmake/bin/lfhft.exe') (Join-Path $PSScriptRoot 'build/lfhft.exe')

    if ($Test) {
        Write-Host 'Running CTest suites ...' -ForegroundColor Cyan
        $ctest = Join-Path (Split-Path -Parent $cmake) 'ctest.exe'
        Invoke-BuildTool $ctest @('--preset', 'windows-gcc')
    }

    Write-Host "Complete | $([math]::Round($timer.Elapsed.TotalSeconds,1))s" -ForegroundColor Green
    exit 0
} catch {
    [Console]::Error.WriteLine("BUILD FAILED: $($_.Exception.Message)")
    exit 1
} finally {
    if ($locked) { $mutex.ReleaseMutex() }
    $mutex.Dispose()
}

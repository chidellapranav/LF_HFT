$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

function Get-TextHash([string]$Text) {
    $hash = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($hash.ComputeHash([Text.Encoding]::UTF8.GetBytes($Text))).Replace('-', '') }
    finally { $hash.Dispose() }
}

function Get-Hash([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Publish-File([string]$Temporary, [string]$Destination) {
    $sourcePath = [IO.Path]::GetFullPath($Temporary)
    $destinationPath = [IO.Path]::GetFullPath($Destination)
    if (Test-Path -LiteralPath $Destination) {
        $backupPath = $destinationPath + '.backup-' + [guid]::NewGuid().ToString('N')
        [IO.File]::Replace($sourcePath, $destinationPath, $backupPath)
        Remove-Item -LiteralPath $backupPath -ErrorAction SilentlyContinue
    } else {
        [IO.File]::Move($sourcePath, $destinationPath)
    }
}

function Test-BuildStamp([string]$Output, [string]$Stamp, [string]$Inputs) {
    if (!(Test-Path -LiteralPath $Output) -or !(Test-Path -LiteralPath $Stamp)) { return $false }
    try {
        $record = @(Get-Content -LiteralPath $Stamp)
        return $record.Count -eq 2 -and $record[0] -eq $Inputs -and $record[1] -eq (Get-Hash $Output)
    } catch { return $false }
}

function Write-BuildStamp([string]$Output, [string]$Stamp, [string]$Inputs) {
    $temporary = "$Stamp.tmp"
    [IO.File]::WriteAllLines([IO.Path]::GetFullPath($temporary), [string[]]@($Inputs, (Get-Hash $Output)))
    Publish-File $temporary $Stamp
}

$mutex = [Threading.Mutex]::new($false, 'Local\LFHFT_BUILD_' + (Get-TextHash $PSScriptRoot.ToLowerInvariant()))
$locked = $false
$timer = [Diagnostics.Stopwatch]::StartNew()
try {
    try { $locked = $mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $locked = $true }
    if (!$locked) { throw 'Another LF/HFT build is already running. Wait for it to finish.' }

    $compiler = (Get-Command g++.exe -CommandType Application).Source
    $version = & $compiler --version
    if ($LASTEXITCODE -ne 0) { throw 'Unable to identify the C++ compiler.' }
    $compilerFile = Get-Item -LiteralPath $compiler
    $compileFlags = @('-std=c++20', '-O2', '-Wall', '-Wextra', '-Wpedantic')
    $linkFlags = @('-static-libgcc', '-static-libstdc++')
    $compilerKey = "$compiler`n$($version -join "`n")`n$($compilerFile.LastWriteTimeUtc.Ticks)`n$($compilerFile.Length)"
    $units = @('main', 'quant', 'scenario', 'analysis', 'factor_model')
    $headers = @(Get-ChildItem -LiteralPath 'src' -Recurse -File | Where-Object Extension -In @('.h','.hpp','.hh','.hxx') | Sort-Object FullName | ForEach-Object { "$($_.FullName):$(Get-Hash $_.FullName)" })
    $common = Get-TextHash ($compilerKey + "`n" + ($compileFlags -join ' ') + "`n" + ($headers -join "`n"))
    New-Item -ItemType Directory -Force -Path 'build/objects' | Out-Null
    Write-Host 'LF/HFT | C++ build' -ForegroundColor Cyan
    Write-Host "Compiler: $($version[0])"
    $objects = @()
    $objectHashes = @()
    $compiled = 0
    for ($i = 0; $i -lt $units.Count; $i++) {
        $unit = $units[$i]
        $source = "src/$unit.cpp"
        $object = "build/objects/$unit.o"
        $stamp = "build/objects/$unit.stamp"
        $inputs = Get-TextHash ($common + "`n" + (Get-Hash $source))
        if (Test-BuildStamp $object $stamp $inputs) {
            Write-Host "[$($i+1)/$($units.Count)] $unit.cpp up to date" -ForegroundColor DarkGray
        } else {
            Write-Host "[$($i+1)/$($units.Count)] Compiling $unit.cpp ..." -ForegroundColor Cyan
            $step = [Diagnostics.Stopwatch]::StartNew()
            $temporary = "$object.tmp"
            & $compiler @compileFlags -c $source -o $temporary
            if ($LASTEXITCODE -ne 0) { throw "Compilation failed for $source (exit $LASTEXITCODE)." }
            Publish-File $temporary $object
            Write-BuildStamp $object $stamp $inputs
            $compiled++
            Write-Host "    OK in $([math]::Round($step.Elapsed.TotalSeconds,1))s" -ForegroundColor Green
        }
        $objects += $object
        $objectHashes += Get-Hash $object
    }

    $output = 'build/lfhft.exe'
    $pending = 'build/lfhft.pending.exe'
    $stamp = 'build/objects/link.stamp'
    $pendingStamp = 'build/objects/pending.stamp'
    $linkInputs = Get-TextHash ($compilerKey + "`n" + ($linkFlags -join ' ') + "`n" + ($objectHashes -join "`n"))
    if (Test-BuildStamp $output $stamp $linkInputs) {
        Write-Host 'Executable up to date.' -ForegroundColor Green
    } else {
        if (!(Test-BuildStamp $pending $pendingStamp $linkInputs)) {
            Write-Host 'Linking lfhft.exe ...' -ForegroundColor Cyan
            $step = [Diagnostics.Stopwatch]::StartNew()
            & $compiler @objects @linkFlags -o $pending
            if ($LASTEXITCODE -ne 0) { throw "Linking failed (exit $LASTEXITCODE)." }
            Write-BuildStamp $pending $pendingStamp $linkInputs
            Write-Host "    OK in $([math]::Round($step.Elapsed.TotalSeconds,1))s" -ForegroundColor Green
        } else {
            Write-Host 'Previously linked executable ready to publish.' -ForegroundColor Cyan
        }
        try { Publish-File $pending $output }
        catch { throw "Cannot replace build/lfhft.exe. Close any running LF/HFT instance and run build.cmd again. The linked executable is retained at $pending. $($_.Exception.Message)" }
        Write-BuildStamp $output $stamp $linkInputs
    }
    Write-Host "Build complete | $compiled of $($units.Count) files compiled | $([math]::Round($timer.Elapsed.TotalSeconds,1))s" -ForegroundColor Green
    exit 0
} catch {
    [Console]::Error.WriteLine("BUILD FAILED: $($_.Exception.Message)")
    exit 1
} finally {
    if ($locked) { $mutex.ReleaseMutex() }
    $mutex.Dispose()
}

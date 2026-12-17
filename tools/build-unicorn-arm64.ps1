#requires -Version 7.0
[CmdletBinding()]
param(
    [string]$ZigPath = "$PSScriptRoot/../.venv/Lib/site-packages/ziglang/zig.exe",
    [string]$Source = "$PSScriptRoot/../.cache/unicorn-src",
    [string]$Output = "$PSScriptRoot/../build/arm64/unicorn.a"
)
$ErrorActionPreference = 'Stop'
$zig = (Resolve-Path -LiteralPath $ZigPath).Path
$outputFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$revision = '8028ec436f2d9376525352dd38ed9ed6b9f6be10' # Unicorn 2.1.4
$remote = 'https://github.com/unicorn-engine/unicorn.git'
$version = & $zig version
if ($LASTEXITCODE) { throw 'Cannot determine Zig version' }
$key = "$revision $version $((Get-FileHash -LiteralPath $PSCommandPath).Hash)"
$stamp = "$outputFile.sha256"
if ((Test-Path -LiteralPath $outputFile -PathType Leaf) -and (Test-Path -LiteralPath $stamp -PathType Leaf)) {
    $signature = "$key $((Get-FileHash -LiteralPath $outputFile).Hash)"
    if ((Get-Content -LiteralPath $stamp -Raw).Trim() -eq $signature) {
        Write-Output 'Using cached Unicorn for Windows ARM64'
        return
    }
}
if (!(Test-Path -LiteralPath "$Source/.git")) {
    git init -q $Source
    if ($LASTEXITCODE) { throw 'Could not initialize Unicorn source cache' }
}
$repo = (Resolve-Path -LiteralPath $Source).Path
git -C $repo cat-file -e "$revision^{commit}" 2>$null
if ($LASTEXITCODE) {
    git -C $repo fetch -q --depth=1 $remote $revision
    if ($LASTEXITCODE) { throw 'Could not fetch Unicorn 2.1.4' }
    git -C $repo update-ref refs/iuwp/unicorn $revision
    if ($LASTEXITCODE) { throw 'Could not retain Unicorn 2.1.4' }
}
if ((git -C $repo rev-parse --verify "$revision^{commit}") -ne $revision) {
    throw 'Invalid Unicorn revision'
}

$dest = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $outputFile)
$stage = (New-Item -ItemType Directory -Path "$dest/unicorn-$([guid]::NewGuid())").FullName
$oldIndex = $env:GIT_INDEX_FILE
try {
    # Read only the pinned C inputs, including in a sparse developer checkout.
    $env:GIT_INDEX_FILE = "$stage/index"
    git -C $repo -c core.sparseCheckout=false read-tree $revision
    if ($LASTEXITCODE) { throw 'Cannot read Unicorn tree' }
    $files = git -C $repo ls-tree -r --name-only $revision -- CMakeLists.txt uc.c list.c include glib_compat qemu msvc/aarch64-softmmu |
        Where-Object { $_ -match '(\.[ch]$|CMakeLists\.txt$)' }
    if ($LASTEXITCODE -or !$files) { throw 'Cannot list Unicorn inputs' }
    git -C $repo -c core.sparseCheckout=false -c core.autocrlf=false checkout-index "--prefix=$stage/" --ignore-skip-worktree-bits -- @files
    if ($LASTEXITCODE) { throw 'Could not extract Unicorn inputs' }
    # Upstream's MSVC host configuration hardcodes x86. Keep the generated
    # ARM64 guest configuration and select the AArch64 TCG backend with MinGW.
    @'
#define HOST_AARCH64 1
#define CONFIG_WIN32 1
#define CONFIG_TCG 1
#define CONFIG_INT128 1
#define CONFIG_ATOMIC64 1
#define CONFIG_PLUGIN 1
'@ | Set-Content -LiteralPath "$stage/config-host.h" -Encoding ascii
    $cmake = Get-Content -LiteralPath "$stage/CMakeLists.txt" -Raw
    function Get-UnicornSources([string]$group) {
        $body = ($cmake -split [regex]::Escape($group), 2)[1].Split(')')[0]
        $matches = [regex]::Matches($body, '(?m)^    (\S+\.c)\r?$')
        if (!$matches.Count) { throw "Missing Unicorn sources in $group" }
        foreach ($match in $matches) { $match.Groups[1].Value }
    }
    $arch = @(Get-UnicornSources 'set(UNICORN_ARCH_COMMON') + @(Get-UnicornSources 'add_library(aarch64-softmmu STATIC')
    $units = $arch + @(Get-UnicornSources 'set(UNICORN_SRCS') + @(Get-UnicornSources 'set(UNICORN_COMMON_SRCS')
    # MinGW uses pthreads for QemuThread and VirtualAlloc for memory.
    $units += 'qemu/util/oslib-win32.c', 'qemu/util/qemu-thread-posix.c'
    # Clang lowers the TCG instruction-cache flush builtin to this compiler-rt
    # helper, which Zig's Windows ARM64 runtime does not currently supply.
    @'
#include <windows.h>
#include <stdlib.h>
void flush_generated_code(char *, char *) __asm__("__clear_cache");
void flush_generated_code(char *start, char *end) {
    if (!FlushInstructionCache(GetCurrentProcess(), start, (SIZE_T)(end - start)))
        abort();
}
'@ | Set-Content -LiteralPath "$stage/cache-win32.c" -Encoding ascii
    $units += 'cache-win32.c'
    $flags = @('cc', '-target', 'aarch64-windows-gnu', '-O2', '-w', '-DNDEBUG', '-DWIN32_LEAN_AND_MEAN',
               '-DUNICORN_HAS_ARM64', "-I$stage", "-I$stage/glib_compat", "-I$stage/qemu",
               "-I$stage/qemu/include", "-I$stage/include", "-I$stage/qemu/tcg", "-I$stage/qemu/tcg/aarch64")
    $objects = $units | ForEach-Object -Parallel {
        $work = $using:stage
        $opts = $using:flags
        if ($_ -in $using:arch) {
            $opts += '-DNEED_CPU_H', '-include', 'aarch64.h', "-I$work/msvc/aarch64-softmmu", "-I$work/qemu/target/arm"
        }
        $object = "$work/$($_.Replace('/', '_')).o"
        & $using:zig @opts -c "$work/$_" -o $object
        if ($LASTEXITCODE) { throw "Cannot compile Unicorn file $_" }
        $object
    } -ThrottleLimit 4
    if ($objects.Count -ne $units.Count) { throw 'Incomplete Unicorn build' }
    & $zig ar rcs "$stage/unicorn.a" @objects
    if ($LASTEXITCODE) { throw 'Cannot archive Unicorn objects' }
    Move-Item -LiteralPath "$stage/unicorn.a" -Destination $outputFile -Force
    "$key $((Get-FileHash -LiteralPath $outputFile).Hash)" | Set-Content -LiteralPath $stamp -Encoding ascii
} finally {
    $env:GIT_INDEX_FILE = $oldIndex
    if ((Split-Path -Parent $stage) -eq $dest.FullName -and (Split-Path -Leaf $stage) -match '^unicorn-[0-9a-f-]{36}$') {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}

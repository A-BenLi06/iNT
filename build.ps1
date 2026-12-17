#requires -Version 7.0
[CmdletBinding()]
param([switch]$Test, [switch]$Arm64, [string]$Sysroot, [switch]$Library)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64') {
        $Arm64 = $true
    }
    function Invoke-BuildTool($program) {
        & $program @args
        if ($LASTEXITCODE -ne 0) { throw "$program exited with $LASTEXITCODE" }
    }

    if (-not (Test-Path .venv/Scripts/python.exe)) {
        Invoke-BuildTool uv venv --python 3.13 .venv
    }
    Invoke-BuildTool uv pip install --python .venv/Scripts/python.exe ziglang==0.14.1 unicorn==2.1.4
    if ($Test -or $Sysroot -or $Library) {
        Invoke-BuildTool uv pip install --python .venv/Scripts/python.exe Pillow==13.0.0
    }
    $packages = '.venv/Lib/site-packages'
    $zig = "$packages/ziglang/zig.exe"
    $unicorn = "$packages/unicorn"
    New-Item -ItemType Directory -Force build | Out-Null

    # The wheel ships an MSVC static archive. Generate a MinGW import library for its DLL.
    # A running guest keeps the DLL open. Only replace it if the wheel changed.
    $runtimeDll = "$unicorn/lib/unicorn.dll"
    if (!(Test-Path -LiteralPath build/unicorn.dll -PathType Leaf) -or
        (Get-FileHash -LiteralPath $runtimeDll).Hash -ne (Get-FileHash -LiteralPath build/unicorn.dll).Hash) {
        Copy-Item -LiteralPath $runtimeDll -Destination build/
    }
    Invoke-BuildTool $zig dlltool -m i386:x86-64 -d src/unicorn.def -l build/unicorn.lib
    $desktop = @('-std=c++20', '-O2', '-Wall', '-Wextra', '-municode', '-Ithird_party/idroid',
                 'src/main.cpp', 'src/desktop.cpp', '-luser32', '-lgdi32', '-lbcrypt', '-lntdll', '-lole32', '-luuid')
    Invoke-BuildTool $zig c++ -target x86_64-windows-gnu @desktop "-I$unicorn/include" src/unicorn.cpp build/unicorn.lib -o build/iuwp.exe
    if ($Arm64) {
        Invoke-BuildTool $zig c++ -target aarch64-windows-gnu @desktop -DIUWP_NATIVE_BACKEND src/native.cpp -o build/iuwp-native-arm64.exe
        ./tools/build-unicorn-arm64.ps1 -ZigPath $zig
        Invoke-BuildTool $zig c++ -target aarch64-windows-gnu @desktop "-I$unicorn/include" src/unicorn.cpp build/arm64/unicorn.a -lws2_32 -lwinmm -o build/iuwp-arm64.exe
    }
    foreach ($source in Get-ChildItem tests/guest/*.c) {
        $name = $source.BaseName
        Invoke-BuildTool $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector $source.FullName -o "build/$name.o"
        Invoke-BuildTool $zig build-exe "build/$name.o" -target aarch64-ios "-L$packages/ziglang/lib/libc/darwin" -fentry=_main -fno-compiler-rt "-femit-bin=build/$name"
    }
    if ($Test -or $Sysroot -or $Library) {
        Invoke-BuildTool $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector src/guest/present.c -o build/submit.o
        foreach ($unit in 'snapshot', 'touch', 'keyboard') {
            Invoke-BuildTool $zig clang -target arm64-apple-ios17.0 -isystem "$packages/ziglang/lib/include" -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector "third_party/ioswine/$unit.m" -o "build/$unit.o"
        }
        Invoke-BuildTool .venv/Scripts/python.exe tests/bridge.py
    }
    if ($Test -or $Sysroot) {
        Invoke-BuildTool $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector tests/system/guest.c -o build/system.o
        foreach ($sample in 'dispatch', 'mutex', 'condition', 'exclusive', 'after', 'runloop', 'graphics', 'display', 'cas', 'frontboard', 'present', 'arenas', 'account') {
            Invoke-BuildTool $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector "tests/system/$sample.c" -o "build/$sample.o"
        }
        foreach ($sample in 'foundation', 'bundle', 'persistence', 'defaults', 'listing', 'uikit', 'offscreen', 'views', 'symbol') {
            Invoke-BuildTool $zig clang -target arm64-apple-ios17.0 -isystem "$packages/ziglang/lib/include" -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector "tests/system/$sample.m" -o "build/$sample.o"
        }
        Invoke-BuildTool $zig clang -target arm64-apple-ios17.0 -c -O2 -ffreestanding -fblocks -mno-red-zone -fno-stack-protector tests/system/trampoline.m -o build/trampoline.o
        foreach ($unit in 'add', 'import', 'init', 'start') {
            Invoke-BuildTool $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector "tests/framework/$unit.c" -o "build/$unit.o"
        }
        Invoke-BuildTool $zig build-lib -dynamic -target aarch64-ios "-L$packages/ziglang/lib/libc/darwin" -fno-compiler-rt --name add build/add.o '-femit-bin=build/libadd.dylib'
        Invoke-BuildTool $zig build-exe -target aarch64-ios "-L$packages/ziglang/lib/libc/darwin" -fno-compiler-rt -fentry=_main build/import.o tests/framework/add.tbd '-femit-bin=build/import'
        Invoke-BuildTool $zig clang -target arm64e-apple-ios17.0 -fptrauth-calls -fptrauth-returns -O2 -ffreestanding -mno-red-zone -fno-stack-protector -c tests/framework/import.c -o build/arm64e.o
        Invoke-BuildTool .venv/Scripts/python.exe tests/ld64.py
        Invoke-BuildTool .venv/Scripts/python.exe tests/taplamp.py
        Invoke-BuildTool $zig cc -target aarch64-ios -c tests/linker.s -o build/linker.o
        Invoke-BuildTool .venv/Scripts/python.exe tests/linker.py
        Invoke-BuildTool $zig c++ -std=c++20 -O2 third_party/idroid/tests/host/machotest.cpp -o build/machotest.exe
        Invoke-BuildTool ./build/machotest.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 third_party/idroid/tests/host/sysctltest.cpp -o build/sysctltest.exe
        Invoke-BuildTool ./build/sysctltest.exe
        foreach ($unit in 'xpcwire', 'scene', 'pointer') {
            Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra "tests/$unit.cpp" -o "build/$unit.exe"
            Invoke-BuildTool "./build/$unit.exe"
        }
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra tests/clipboard.cpp -luser32 -ladvapi32 -o build/clipboard.exe
        Invoke-BuildTool ./build/clipboard.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Ithird_party/idroid tests/input.cpp -o build/input.exe
        Invoke-BuildTool ./build/input.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Ithird_party/idroid tests/inbox.cpp -lntdll -lbcrypt -o build/inbox.exe
        Invoke-BuildTool ./build/inbox.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Ithird_party/idroid tests/mutations.cpp -lntdll -lbcrypt -o build/mutations.exe
        Invoke-BuildTool ./build/mutations.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Ithird_party/idroid tests/volume.cpp -lntdll -o build/volume.exe
        Invoke-BuildTool ./build/volume.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Ithird_party/idroid tests/flock.cpp -o build/test-flock.exe
        Invoke-BuildTool ./build/test-flock.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Isrc -Ithird_party/idroid tests/native_memory.cpp -lbcrypt -o build/native-memory.exe
        Invoke-BuildTool ./build/native-memory.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -municode -Ithird_party/idroid tests/codesign.cpp -lbcrypt -o build/codesign.exe
        Invoke-BuildTool ./build/codesign.exe build/signed-probe
        Invoke-BuildTool .venv/Scripts/python.exe tests/runtime.py
        Invoke-BuildTool .venv/Scripts/python.exe tests/ipa.py
        if ($Test) {
            Invoke-BuildTool .venv/Scripts/python.exe tests/catalog.py
            Invoke-BuildTool .venv/Scripts/python.exe tests/ipa_icons.py
        }
        ./tests/desktop-shortcut.ps1
        Invoke-BuildTool .venv/Scripts/python.exe tests/cache.py
        if ($Sysroot) {
            Invoke-BuildTool .venv/Scripts/python.exe tests/frameworks.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/persistence.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/defaults.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/sqlite.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/firmware.py $Sysroot
        }
        if ($Arm64) {
            Invoke-BuildTool .venv/Scripts/python.exe tests/arm64.py
        }
    }
    if ($Library) {
        ./tools/build-library.ps1 -Arm64:$Arm64
    }
} finally {
    Pop-Location
}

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
        # On Windows the previous linker output can briefly be delete-pending.
        # Retry only that write failure. Never repeat a test or a package install.
        if ($program -eq $zig -or $args[0] -eq 'tests/ld64.py') {
            for ($attempt = 0; $attempt -le 2; $attempt++) {
                $messages = & $program @args 2>&1
                $code = $LASTEXITCODE
                if ($code -eq 0) {
                    $messages
                    return
                }
                if ($attempt -eq 2 -or !($messages -match '^(?:rust-lld|lld-link): error: failed to write output .+: permission denied$')) {
                    $messages
                    throw "$program exited with $code"
                }
                Write-Warning "Linker output temporarily inaccessible. Retrying in 500 ms."
                Start-Sleep -Milliseconds 500
            }
        }
        & $program @args
        if ($LASTEXITCODE -ne 0) { throw "$program exited with $LASTEXITCODE" }
    }

    if (-not (Test-Path .venv/Scripts/python.exe)) {
        Invoke-BuildTool uv venv --python 3.13 .venv
    }
    Invoke-BuildTool uv pip install --python .venv/Scripts/python.exe ziglang==0.14.1
    if ($Test -or $Sysroot -or $Library) {
        Invoke-BuildTool uv pip install --python .venv/Scripts/python.exe Pillow==13.0.0
    }
    $packages = '.venv/Lib/site-packages'
    $zig = "$packages/ziglang/zig.exe"
    New-Item -ItemType Directory -Force build | Out-Null
    if ($Test) { Invoke-BuildTool .venv/Scripts/python.exe tests/modules.py }

    $desktop = @('-std=c++20', '-O2', '-Wall', '-Wextra', '-municode', '-Ithird_party/idroid',
                 'src/main.cpp', 'src/windows/desktop.cpp', '-luser32', '-lgdi32', '-lbcrypt', '-lntdll', '-lole32', '-luuid', '-limm32')
    function Build-TranslatedHost($architecture, $target, $exe) {
        ./tools/build-unicorn.ps1 -ZigPath $zig -Architecture $architecture
        Invoke-BuildTool $zig c++ -target $target @desktop "-Ibuild/$architecture/include" src/execution/unicorn.cpp "build/$architecture/unicorn.a" -lws2_32 -liphlpapi -lcrypt32 -lwinmm -o $exe
    }
    Build-TranslatedHost x64 x86_64-windows-gnu build/iuwp.exe
    if ($Arm64) {
        Invoke-BuildTool $zig c++ -target aarch64-windows-gnu @desktop -DIUWP_NATIVE_BACKEND src/execution/native.cpp -lws2_32 -liphlpapi -lcrypt32 -o build/iuwp-native-arm64.exe
        Build-TranslatedHost arm64 aarch64-windows-gnu build/iuwp-arm64.exe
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
        foreach ($sample in 'dispatch', 'mutex', 'condition', 'exclusive', 'after', 'runloop', 'graphics', 'display', 'cas', 'frontboard', 'present', 'arenas', 'account', 'network', 'netwait', 'pthread', 'interfaces') {
            Invoke-BuildTool $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector "tests/system/$sample.c" -o "build/$sample.o"
        }
        foreach ($sample in 'foundation', 'bundle', 'persistence', 'defaults', 'listing', 'uikit', 'offscreen', 'views', 'symbol', 'stream', 'urlsession', 'trust') {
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
        foreach ($unit in 'xpcwire', 'scene', 'pointer', 'trust_wire') {
            Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra "tests/$unit.cpp" -o "build/$unit.exe"
            Invoke-BuildTool "./build/$unit.exe"
        }
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Ithird_party/idroid tests/trust_ports.cpp -lbcrypt -lws2_32 -lcrypt32 -o build/trust_ports.exe
        Invoke-BuildTool ./build/trust_ports.exe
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
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Isrc -Ithird_party/idroid tests/native_memory.cpp -lbcrypt -lws2_32 -liphlpapi -lcrypt32 -o build/native-memory.exe
        Invoke-BuildTool ./build/native-memory.exe
        Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -municode -Ithird_party/idroid tests/codesign.cpp -lbcrypt -o build/codesign.exe
        Invoke-BuildTool ./build/codesign.exe build/signed-probe
        Invoke-BuildTool .venv/Scripts/python.exe tests/runtime.py
        if ($Sysroot) {
            Invoke-BuildTool .venv/Scripts/python.exe tests/network.py --sysroot $Sysroot
        } else {
            Invoke-BuildTool .venv/Scripts/python.exe tests/network.py
        }
        Invoke-BuildTool .venv/Scripts/python.exe tests/ipa.py
        if ($Test) {
            Invoke-BuildTool .venv/Scripts/python.exe tests/catalog.py
            Invoke-BuildTool .venv/Scripts/python.exe tests/ipa_icons.py
        }
        ./tests/desktop-shortcut.ps1
        Invoke-BuildTool .venv/Scripts/python.exe tests/cache.py
        if ($Sysroot) {
            Invoke-BuildTool .venv/Scripts/python.exe tests/arm64e_threads.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/file_watch.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/frameworks.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/persistence.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/defaults.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/sqlite.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/firmware.py $Sysroot
            Invoke-BuildTool .venv/Scripts/python.exe tests/lifecycle.py $Sysroot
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

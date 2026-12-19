#requires -Version 7.0
$ErrorActionPreference = 'Stop'
Push-Location "$PSScriptRoot/../../.."
try {
    $out = 'build/arch-bridge'
    New-Item -ItemType Directory -Force "$out/src" | Out-Null
    # Use one private source snapshot for all translation units. The normal
    # build never sees the hook or the read-only Process page query.
    Copy-Item -Path src/main.cpp -Destination "$out/src" -Force
    foreach ($module in Get-ChildItem src -Directory) {
        if ($module.Name -notin 'guest','library') {
            Copy-Item -LiteralPath $module.FullName -Destination "$out/src" -Recurse -Force
        }
    }
    # Keep relative imports of the C protocol and upstream headers intact.
    New-Item -ItemType Directory -Force "$out/src/guest", "$out/third_party/ioswine", "$out/third_party/x86sim" | Out-Null
    Copy-Item src/guest/*.h "$out/src/guest" -Force
    Copy-Item third_party/ioswine/*.hpp,third_party/ioswine/*.h "$out/third_party/ioswine" -Force
    Copy-Item third_party/x86sim/*.h "$out/third_party/x86sim" -Force
    function Insert-BridgeProbe($file, $anchor, $code) {
        $path = "$out/src/$file"
        $source = Get-Content -LiteralPath $path -Raw
        if (($source.Split([string[]]@($anchor), [StringSplitOptions]::None)).Count -ne 2) {
            throw "Expected one insertion point for $anchor"
        }
        Set-Content -LiteralPath $path -Value $source.Replace($anchor, "$code`n$anchor") -NoNewline
    }
    Insert-BridgeProbe darwin/process.hpp '    std::optional<unsigned> pageProtection(' @'
    bool bridgeBuffer(uint64_t address, size_t length, unsigned rights) const {
        if (!range_in_guest(address, length) || cache->overlaps(address, length)) return false;
        for (auto p = round_down(address); p < address + length; p += kPage) {
            auto it = pages.find(p);
            if (it == pages.end()) return false;
            const auto& page = it->second;
            if (page.media || page.view || (page.prot & 4) || (page.prot & rights) != rights)
                return false;
        }
        return true;
    }
'@
    Insert-BridgeProbe execution/unicorn.cpp '    void traceStop()' '    #include "memmove.inc"'
    Insert-BridgeProbe execution/unicorn.cpp '        initial.save(uc);' '        if (cache) armBridge();'
    $zig = '.venv/Lib/site-packages/ziglang/zig.exe'
    & $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -municode `
        -Ithird_party/idroid -Ibuild/x64/include -Isrc "-I$PSScriptRoot" `
        "$out/src/main.cpp" "$out/src/windows/desktop.cpp" "$out/src/execution/unicorn.cpp" build/x64/unicorn.a `
        -luser32 -lgdi32 -lbcrypt -lntdll -lole32 -luuid -limm32 -lws2_32 -liphlpapi -lcrypt32 -lwinmm `
        -o "$out/x3.exe"
    if ($LASTEXITCODE) { throw "X3 host build failed" }
} finally {
    Pop-Location
}

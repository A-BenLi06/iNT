#requires -Version 7.3
[CmdletBinding()]
param(
    [ValidateSet('Quick', 'Kernel', 'Framework', 'Applications', 'Services', 'Performance', 'SystemBoot', 'Platform', 'Full')]
    [string]$Suite = 'Quick',
    [string[]]$Case,
    [string]$Sysroot,
    [string]$NotifyProbe = "$PSScriptRoot/build/notify/Bundle/notify",
    [string]$AidokuIpa,
    [string]$UtmIpa,
    [string]$CalculatorIpa,
    [string]$TrustSysroot,
    [string]$TrustChain,
    [string]$BootSysroot,
    [string]$PortableZip,
    [ValidateRange(1, 20)][int]$Repeat = 3,
    [ValidateRange(2, 64)][int]$BootProcessLimit
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if ($BootProcessLimit -and -not $BootSysroot) { throw '-BootProcessLimit requires -BootSysroot' }
foreach ($parameter in 'Sysroot', 'NotifyProbe', 'AidokuIpa', 'UtmIpa', 'CalculatorIpa', 'TrustSysroot', 'TrustChain', 'BootSysroot', 'PortableZip') {
    $value = Get-Variable -Name $parameter -ValueOnly
    if ($value) { Set-Variable -Name $parameter -Value ([IO.Path]::GetFullPath($value, $PWD.Path)) }
}
Push-Location $PSScriptRoot
try {
    $report = New-Item -ItemType Directory -Path "build/test-results/$([Guid]::NewGuid())" -Force
    $results = [Collections.Generic.List[object]]::new()
    $python = '.venv/Scripts/python.exe'
    $architecture = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()
    $hostFile = if ($architecture -eq 'Arm64') { 'build/iuwp-arm64.exe' } else { 'build/iuwp.exe' }

    function Invoke-RegressionCase {
        param(
            [string]$Group,
            [string]$Name,
            [string[]]$Arguments,
            [string[]]$RequiredFiles = @(),
            [string]$Unavailable
        )
        if ($Suite -ne 'Full' -and $Suite -ne $Group) { return }
        if ($Case -and $Name -notin $Case) { return }
        $missing = @($python) + $RequiredFiles | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) }
        $reason = if ($Unavailable) { $Unavailable } elseif ($missing) { "Missing files: $($missing -join ', ')" }
        $log = $null
        $code = $null
        $elapsed = 0.0
        if ($reason) {
            $status = 'unavailable'
        } else {
            $log = "$Name.log"
            $timer = [Diagnostics.Stopwatch]::StartNew()
            & "./$python" -B @Arguments *> (Join-Path $report.FullName $log)
            $code = $LASTEXITCODE
            $elapsed = $timer.Elapsed.TotalSeconds
            $status = if ($code -eq 0) { 'passed' } else { 'failed' }
        }
        $results.Add([pscustomobject]@{
            group = $Group; name = $Name; status = $status; exitCode = $code
            elapsedSeconds = [math]::Round($elapsed, 3); log = $log; reason = $reason
        })
        Write-Host "$Name $status $reason"
    }

    $systemMissing = if (!$Sysroot) { 'Specify -Sysroot with a local iOS system directory.' }
    $appMissing = if (!$AidokuIpa) { 'Specify -AidokuIpa with the verified Aidoku fixture.' } else { $systemMissing }
    $parallelMissing = if (!$UtmIpa) { 'Specify -UtmIpa with the verified UTM Remote fixture.' } else { $appMissing }
    $calculatorMissing = if (!$CalculatorIpa) { 'Specify -CalculatorIpa with the verified Calculator fixture.' } else { $systemMissing }
    $serviceMissing = if ($architecture -ne 'X64') { 'The WSM service bridge currently targets x64.' } else { $systemMissing }
    $trustMissing = if (!$TrustSysroot -or !$TrustChain) { 'Specify -TrustSysroot and -TrustChain for offline replay.' }
    $bootMissing = if (!(Select-String -Path tests/cache.py -Pattern 'def test_boot_identity' -Quiet)) {
        'System Mode boot tests are available on the System Mode development branch.'
    }
    Invoke-RegressionCase Quick modules @('tests/modules.py')
    Invoke-RegressionCase Quick launcher @('-m', 'unittest', 'discover', '-s', 'tests', '-p', 'ipa.py', '-k', 'Launcher')
    Invoke-RegressionCase Quick window-drop @('-m', 'unittest', 'discover', '-s', 'tests', '-p', 'window_picker.py', '-k', 'test_drop')
    Invoke-RegressionCase Kernel runtime @('tests/runtime.py') @($hostFile, 'build/hello', 'build/memory')
    Invoke-RegressionCase Kernel cache @('tests/cache.py') @($hostFile)
    Invoke-RegressionCase Framework frameworks @('tests/frameworks.py', $Sysroot) @($hostFile, "$Sysroot/usr/lib/dyld") $systemMissing
    Invoke-RegressionCase Framework persistence @('tests/persistence.py', $Sysroot) @($hostFile, "$Sysroot/usr/lib/dyld") $systemMissing
    Invoke-RegressionCase Applications aidoku @('tests/aidoku.py', $Sysroot, $AidokuIpa) @($hostFile, "$Sysroot/usr/lib/dyld", $AidokuIpa, 'build/Runtime/iUWPUIKit.dylib') $appMissing
    Invoke-RegressionCase Applications parallel-aidoku-utm @('tests/parallel_apps.py', $Sysroot, $AidokuIpa, $UtmIpa) @($hostFile, "$Sysroot/usr/lib/dyld", $AidokuIpa, $UtmIpa, 'build/Runtime/iUWPUIKit.dylib') $parallelMissing
    Invoke-RegressionCase Applications calculator-window @('tests/calculator.py', $Sysroot, $CalculatorIpa) @($hostFile, "$Sysroot/usr/lib/dyld", $CalculatorIpa, 'build/Runtime/iUWPUIKit.dylib') $calculatorMissing
    Invoke-RegressionCase Services named-session @('tests/named_session.py', $Sysroot, '--on-demand') @($hostFile, 'build/phase3-sessiond.exe', 'build/iuwp_phase3.dll', '.cache/ioswine/.git/HEAD', "$Sysroot/usr/lib/dyld") $serviceMissing
    Invoke-RegressionCase Services named-catalog @('tests/named_session.py', $Sysroot, '--catalog') @($hostFile, 'build/phase3-sessiond.exe', 'build/iuwp_phase3.dll', '.cache/ioswine/.git/HEAD', "$Sysroot/usr/lib/dyld") $serviceMissing
    $notifyArgs = @('tests/notify_service.py', $Sysroot, '--host', $hostFile, '--probe', $NotifyProbe)
    $notifyFiles = @($hostFile, 'build/phase3-sessiond.exe', 'build/iuwp_phase3.dll', "$Sysroot/usr/lib/dyld",
                     "$Sysroot/usr/sbin/notifyd", $NotifyProbe)
    Invoke-RegressionCase Services notifyd-registration @($notifyArgs + @('--evidence-dir', (Join-Path $report.FullName 'notifyd-registration'))) $notifyFiles $serviceMissing
    if ('notifyd-revoke' -in $Case) {
        Invoke-RegressionCase Services notifyd-revoke @($notifyArgs + @('--revoke', '--evidence-dir',
            (Join-Path $report.FullName 'notifyd-revoke'))) $notifyFiles $serviceMissing
    }
    if ('notifyd-roundtrip' -in $Case) {
        Invoke-RegressionCase Services notifyd-roundtrip @($notifyArgs + @('--roundtrip', '--evidence-dir',
            (Join-Path $report.FullName 'notifyd-roundtrip'))) $notifyFiles $serviceMissing
    }
    Invoke-RegressionCase Services pasteboard-parallel @('tests/pasted.py', $Sysroot, '--parallel') @($hostFile, 'build/phase3-sessiond.exe', 'build/iuwp_phase3.dll', 'build/Runtime/iUWPPasted', '.cache/ioswine/.git/HEAD', "$Sysroot/usr/lib/dyld") $serviceMissing
    Invoke-RegressionCase Services secitem @('tests/secitem.py', $Sysroot) @($hostFile, '.cache/ioswine/.git/HEAD', "$Sysroot/usr/lib/dyld") $systemMissing
    Invoke-RegressionCase Services trust-offline @('tests/public_trust.py', $TrustSysroot, '--chain', $TrustChain) @($hostFile, "$TrustSysroot/usr/libexec/trustd", $TrustChain) $trustMissing
    Invoke-RegressionCase Performance aidoku-first-frame @('tests/aidoku_benchmark.py', $Sysroot, $AidokuIpa, '--repeat', "$Repeat") @($hostFile, "$Sysroot/usr/lib/dyld", $AidokuIpa, 'build/Runtime/iUWPUIKit.dylib') $appMissing
    $bootIpcMissing = if ($architecture -ne 'X64') { 'Cross-process bootstrap currently needs the x64 WSM bridge.' }
    $bootAbi = @(
        'tests/cache.py', '-k', 'boot_identity', '-k', 'boot_spawns', '-k', 'boot_requires',
        '-k', 'boot_rejects', '-k', 'boot_system_data', '-k', 'system_data_requires_separate',
        '-k', 'boot_nested_spawn', '-k', 'boot_child_execve', '-k', 'boot_observes_child_identity',
        '-k', 'boot_registered_memory', '-k', 'boot_jetsam_profile', '-k', 'boot_spawn_coalitions'
    )
    $bootFixtures = @($hostFile, 'build/boot', 'build/linker-probe', 'build/spawn', 'build/spawn.o', 'build/signed-probe')
    Invoke-RegressionCase SystemBoot boot-abi $bootAbi $bootFixtures $bootMissing
    $bootIpc = @('tests/cache.py', '-k', 'boot_inherits_bootstrap', '-k', 'boot_inherits_registered', '-k', 'boot_preserves_bootstrap')
    Invoke-RegressionCase SystemBoot boot-bootstrap $bootIpc @($hostFile, 'build/linker-probe', 'build/bootipc', 'build/iuwp_phase3.dll') $bootIpcMissing
    $bootCredentials = @('tests/cache.py', '-k', 'boot_drops_spawn_credentials')
    Invoke-RegressionCase SystemBoot boot-credentials $bootCredentials @($hostFile, 'build/linker-probe', 'build/bootipc.o', 'build/iuwp_phase3.dll') $bootIpcMissing
    $bootAppPolicy = @('tests/cache.py', '-k', 'boot_sets_foreground_policy')
    Invoke-RegressionCase SystemBoot boot-app-policy $bootAppPolicy @($hostFile, 'build/linker-probe', 'build/bootipc.o') $bootMissing
    $bootPorts = @('tests/cache.py', '-k', 'boot_applies_port_hard_limit')
    Invoke-RegressionCase SystemBoot boot-port-space $bootPorts @($hostFile, 'build/linker-probe', 'build/bootipc.o') $bootMissing
    if ($BootSysroot) {
        $originalBoot = @('tests/userspace.py', $BootSysroot, '--host', $hostFile,
                          '--evidence-dir', (Join-Path $report.FullName 'original-boot'),
                          '--timeout-ms', '180000', '--instruction-limit', '1500000000')
        if ($BootProcessLimit) { $originalBoot += @('--boot-process-limit', "$BootProcessLimit") }
        Invoke-RegressionCase SystemBoot original-boot-checkpoint $originalBoot `
            @($hostFile, 'build/iuwp_phase3.dll', "$BootSysroot/sbin/launchd", "$BootSysroot/usr/lib/dyld") $bootIpcMissing
    }
    $platformName = if ($architecture -eq 'Arm64') { 'arm64-runtime' } else { 'pe-headers-and-x64-runtime' }
    Invoke-RegressionCase Platform $platformName @('tests/arm64.py') @('build/iuwp.exe', 'build/iuwp-arm64.exe', 'build/iuwp-native-arm64.exe')
    if ($PortableZip) {
        $portableArgs = @('tests/portable.py', $PortableZip)
        $portableFiles = @($PortableZip)
        if ($Sysroot) {
            $portableArgs += $Sysroot
            $portableFiles += @('build/TapLamp.ipa', "$Sysroot/usr/lib/dyld")
        }
        Invoke-RegressionCase Platform portable-preview $portableArgs $portableFiles
    }
    $unmatched = @($Case | Where-Object { $_ -notin $results.name })
    if ($unmatched) { throw "No matching case in $Suite suite: $($unmatched -join ', ')" }
    $commit = git rev-parse HEAD 2>$null
    $manifest = [pscustomobject]@{
        schema = 1; suite = $Suite; commit = $commit; architecture = $architecture
        osVersion = [Environment]::OSVersion.Version.ToString()
        startedFromDirtySource = [bool](git status --porcelain --untracked-files=normal 2>$null)
        completedAt = [DateTimeOffset]::Now.ToString('o'); cases = $results.ToArray()
    }
    $resultPath = Join-Path $report.FullName 'results.json'
    $manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $resultPath -Encoding utf8
    Write-Host $resultPath
    if ($results.status -contains 'failed') { exit 1 }
    if ($results.status -contains 'unavailable') { exit 2 }
} finally {
    Pop-Location
}

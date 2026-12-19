#requires -Version 7.0
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$tool = Join-Path $root 'tools\desktop-shortcut.ps1'
$python = Join-Path $root '.venv\Scripts\pythonw.exe'
$launcher = Join-Path $root 'tools\ipa.py'
$shell = New-Object -ComObject WScript.Shell
$folder = Join-Path ([IO.Path]::GetTempPath()) "iuwp $([guid]::NewGuid())"
[IO.Directory]::CreateDirectory($folder) | Out-Null
try {
    $file = Join-Path $folder '测试 应用.lnk'
    $default = Join-Path $folder 'default.lnk'
    $networkFile = Join-Path $folder 'network.lnk'
    $invalidUIKit = Join-Path $folder 'missing-sysroot.lnk'
    $library = Join-Path $folder '应用 数据'
    $sysroot = Join-Path $folder '系统 镜像'
    $hostPath = Join-Path $folder '测试 主机.exe'
    $identifier = 'org.iuwp.test'
    & $tool -Identifier $identifier -Output $file -Library $library -UIKit -Sysroot $sysroot -Display '320x480@2' -HostPath $hostPath
    & $tool -Identifier $identifier -Output $default
    $expected = '"{0}" --library "{1}" run --window --reuse-window --uikit --sysroot "{2}" --display 320x480@2 --host "{3}" {4}' -f
        $launcher, $library, $sysroot, $hostPath, $identifier
    $defaultArgs = '"{0}" --library "{1}" run --window --reuse-window {2}' -f $launcher, (Join-Path $env:LOCALAPPDATA 'iUWP\Apps'), $identifier
    foreach ($path in $file, $default) {
        $link = $shell.CreateShortcut($path)
        $arguments = if ($path -eq $file) { $expected } else { $defaultArgs }
        if ($link.TargetPath -ne $python -or $link.WorkingDirectory -ne $root -or $link.Arguments -cne $arguments) {
            throw "Unexpected shortcut at $path with arguments $($link.Arguments)"
        }
    }
    foreach ($mode in 'off', 'loopback', 'client') {
        & $tool -Identifier $identifier -Output $networkFile -Network $mode
        $arguments = $shell.CreateShortcut($networkFile).Arguments
        if ($arguments -cne $defaultArgs.Replace('--reuse-window', "--reuse-window --network $mode")) {
            throw "Unexpected network arguments $arguments"
        }
        [IO.File]::Delete($networkFile)
    }
    try {
        & $tool -Identifier $identifier -Output $networkFile -Network 'all'
        throw 'Unexpectedly accepted invalid -Network'
    } catch [System.Management.Automation.ParameterBindingException] {
        if ($_.Exception.ParameterName -ne 'Network') { throw }
    }
    if (Test-Path -LiteralPath $networkFile) { throw 'Created a shortcut with invalid network mode' }
    $hash = (Get-FileHash -LiteralPath $file).Hash
    foreach ($invalid in $file, (Join-Path $folder 'bad.url')) {
        $rejected = $false
        try { & $tool -Identifier $identifier -Output $invalid } catch { $rejected = $true }
        if (!$rejected) { throw "Unexpectedly accepted $invalid" }
    }
    if ((Get-FileHash -LiteralPath $file).Hash -ne $hash) { throw 'Existing shortcut changed' }
    try {
        & $tool -Identifier $identifier -Output $invalidUIKit -UIKit
        throw 'Unexpectedly accepted -UIKit without a system root'
    } catch {
        if ($_.Exception.Message -notmatch '-Sysroot') { throw }
    }
    if (Test-Path -LiteralPath $invalidUIKit) { throw 'Created an invalid UIKit shortcut' }
    'Desktop shortcut checks passed'
} finally {
    [IO.File]::Delete($file)
    [IO.File]::Delete($default)
    [IO.File]::Delete($networkFile)
    [IO.File]::Delete($invalidUIKit)
    [IO.Directory]::Delete($folder)
}

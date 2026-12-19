#requires -Version 7.0
param(
    [Parameter(Mandatory)][ValidatePattern('^[a-zA-Z0-9.][a-zA-Z0-9.-]*$')][string]$Identifier,
    [Parameter(Mandatory)][string]$Output,
    [string]$Library = (Join-Path $env:LOCALAPPDATA 'iUWP\Apps'),
    [string]$Sysroot,
    [switch]$UIKit,
    [ValidatePattern('^\d+(\.\d+)?x\d+(\.\d+)?(@\d+(\.\d+)?)?$')][string]$Display,
    [string]$HostPath,
    [ValidateSet('off', 'loopback', 'client', IgnoreCase = $false)][string]$Network
)
$ErrorActionPreference = 'Stop'
if ($UIKit -and !$Sysroot) { throw 'UIKit requires -Sysroot' }

function Get-ShortcutArgumentPath([string]$Path) {
    $absolute = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
    if ($absolute.Contains('"')) { throw 'Invalid quote in path' }
    # A run of backslashes immediately before a closing quote must be doubled.
    return '"' + ($absolute -replace '(\\+)$', '$1$1') + '"'
}

$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
if ([IO.Path]::GetExtension($destination) -ine '.lnk') { throw 'Output must be a .lnk file' }
if (Test-Path -LiteralPath $destination) { throw "Output already exists: $destination" }
$root = Split-Path -Parent $PSScriptRoot
$python = Join-Path $root '.venv\Scripts\pythonw.exe'
if (!(Test-Path -LiteralPath $python -PathType Leaf)) { throw "Missing $python" }
$arguments = @(
    Get-ShortcutArgumentPath (Join-Path $PSScriptRoot 'ipa.py')
    '--library'
    Get-ShortcutArgumentPath $Library
    'run'
    '--window'
    '--reuse-window'
    if ($Network) { '--network'; $Network }
    if ($UIKit) { '--uikit' }
    if ($Sysroot) { '--sysroot'; Get-ShortcutArgumentPath $Sysroot }
    if ($Display) { '--display'; $Display }
    if ($HostPath) { '--host'; Get-ShortcutArgumentPath $HostPath }
    $Identifier
) -join ' '

# Publish without overwriting a file created concurrently.
$temporary = Join-Path ([IO.Path]::GetDirectoryName($destination)) "$([guid]::NewGuid()).lnk"
try {
    $shell = New-Object -ComObject WScript.Shell
    $link = $shell.CreateShortcut($temporary)
    $link.TargetPath = $python
    $link.WorkingDirectory = $root
    $link.Arguments = $arguments
    $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData(
        [Text.Encoding]::UTF8.GetBytes($Identifier))).ToLowerInvariant()
    $data = Join-Path $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Library) "$hash\data"
    $installed = [IO.Directory]::Exists($data)
    if ($installed) {
        if (!('Iuwp.Library.ShortcutIdentity' -as [type])) {
            Add-Type -Path (Join-Path $root 'src\library\ShortcutIdentity.cs')
        }
        $icon = [Iuwp.Library.ShortcutIdentity]::IconPath($data)
        if ($icon) { $link.IconLocation = "$icon,0" }
    }
    $link.Save()
    if ($installed) {
        [Iuwp.Library.ShortcutIdentity]::Stamp($temporary, $data)
    }
    [IO.File]::Move($temporary, $destination)
} finally {
    [IO.File]::Delete($temporary)
}

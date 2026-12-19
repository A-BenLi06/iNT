#requires -Version 5.1
<#
.SYNOPSIS
    Download an official Apple Silicon macOS IPSW firmware image from Apple CDN
    with multi-connection parallel HTTP Range resume.

.DESCRIPTION
    Resolves the official Apple CDN download URL and expected checksums via the
    ipsw.me v4 API (or accepts an explicit -Url), downloads remaining bytes in
    parallel chunks directly into the target file (zero temporary merge space),
    verifies SHA-256 / SHA-1 integrity, and writes a sidecar .manifest.json.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\scripts\fetch-ipsw.ps1 -Device MacBookAir10,1 -OutDir .\firmware -Connections 16
#>

[CmdletBinding()]
param(
    [string]$Device = "MacBookAir10,1",
    [string]$Build = "",
    [string]$Version = "",
    [string]$OutDir = (Join-Path (Split-Path -Parent $PSScriptRoot) "firmware"),
    [string]$Url = "",
    [string]$ExpectedSha256 = "",
    [string]$ExpectedSha1 = "",
    [int]$Connections = 16
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

if ($Connections -lt 1) { $Connections = 1 }
if ($Connections -gt 32) { $Connections = 32 }

if (-not (Test-Path -LiteralPath $OutDir)) {
    New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
}
$OutDirResolved = (Resolve-Path -LiteralPath $OutDir).Path

$SelectedFirmware = $null
$ExpectedSize = [int64]0

if ([string]::IsNullOrWhiteSpace($Url)) {
    $ApiUrl = "https://api.ipsw.me/v4/device/$Device`?type=ipsw"
    Write-Host "[fetch-ipsw] Querying $ApiUrl ..."
    $Response = Invoke-RestMethod -Uri $ApiUrl -Method Get -TimeoutSec 30

    if (-not $Response -or -not $Response.firmwares -or $Response.firmwares.Count -eq 0) {
        throw "No IPSW entries returned for device '$Device'."
    }

    $Candidates = @($Response.firmwares)
    if (-not [string]::IsNullOrWhiteSpace($Build)) {
        $Candidates = @($Candidates | Where-Object { $_.buildid -ieq $Build })
    } elseif (-not [string]::IsNullOrWhiteSpace($Version)) {
        $Candidates = @($Candidates | Where-Object { $_.version -ieq $Version })
    } else {
        $Signed = @($Candidates | Where-Object { $_.signed -eq $true })
        if ($Signed.Count -gt 0) {
            $Candidates = $Signed
        }
    }

    if ($Candidates.Count -eq 0) {
        throw "No matching IPSW found for Device='$Device', Build='$Build', Version='$Version'."
    }

    $SelectedFirmware = $Candidates[0]
    $Url = [string]$SelectedFirmware.url
    $ExpectedSize = [int64]$SelectedFirmware.filesize
    if ([string]::IsNullOrWhiteSpace($ExpectedSha1) -and $SelectedFirmware.PSObject.Properties.Name -contains "sha1sum") {
        $ExpectedSha1 = [string]$SelectedFirmware.sha1sum
    }
    if ([string]::IsNullOrWhiteSpace($ExpectedSha256) -and $SelectedFirmware.PSObject.Properties.Name -contains "sha256sum") {
        $ExpectedSha256 = [string]$SelectedFirmware.sha256sum
    }

    Write-Host ("[fetch-ipsw] Selected: Device={0} Version={1} Build={2} Size={3:N0} bytes" -f `
        $Device, $SelectedFirmware.version, $SelectedFirmware.buildid, $ExpectedSize)
}

$Uri = [System.Uri]$Url
$FileName = [System.IO.Path]::GetFileName($Uri.AbsolutePath)
if ([string]::IsNullOrWhiteSpace($FileName) -or -not $FileName.EndsWith(".ipsw", [System.StringComparison]::OrdinalIgnoreCase)) {
    $FileName = "UniversalMac_${Device}.ipsw"
}

$DestPath = Join-Path $OutDirResolved $FileName
$StatePath = "$DestPath.ranges.json"
$ManifestPath = "$DestPath.manifest.json"

$AddTypeParams = @{}
if ($PSVersionTable.PSEdition -eq "Desktop") {
    $AddTypeParams["ReferencedAssemblies"] = @("System.Net.Http")
}

Add-Type @AddTypeParams -TypeDefinition @"
using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Threading;
using System.Threading.Tasks;

public sealed class ParallelRangeDownloader
{
    public sealed class Segment
    {
        public int Index;
        public long Start;
        public long Current;
        public long End; // inclusive
    }

    public static long ProbeLength(string url)
    {
        using (var handler = new HttpClientHandler { AllowAutoRedirect = true, MaxConnectionsPerServer = 64 })
        using (var client = new HttpClient(handler))
        {
            var req = new HttpRequestMessage(HttpMethod.Get, url);
            req.Headers.Range = new RangeHeaderValue(0, 0);
            using (var resp = client.SendAsync(req, HttpCompletionOption.ResponseHeadersRead).GetAwaiter().GetResult())
            {
                resp.EnsureSuccessStatusCode();
                if (resp.Content.Headers.ContentRange != null && resp.Content.Headers.ContentRange.Length.HasValue)
                {
                    return resp.Content.Headers.ContentRange.Length.Value;
                }
                throw new InvalidOperationException("Server did not return Content-Range total length.");
            }
        }
    }

    public static void DownloadSegments(string url, string destPath, long totalSize, Segment[] segments, Action<Segment[]> saveState)
    {
        using (var fs = new FileStream(destPath, FileMode.OpenOrCreate, FileAccess.Write, FileShare.ReadWrite))
        {
            if (fs.Length != totalSize)
            {
                fs.SetLength(totalSize);
            }
        }

        long initialRemaining = 0;
        foreach (var s in segments)
        {
            if (s.Current <= s.End)
                initialRemaining += (s.End - s.Current + 1);
        }
        if (initialRemaining == 0)
        {
            Console.WriteLine("[fetch-ipsw] All segments already completed.");
            return;
        }

        long downloadedNow = 0;
        int activeWorkers = segments.Length;
        object stateLock = new object();
        var sw = Stopwatch.StartNew();

        using (var handler = new HttpClientHandler { AllowAutoRedirect = true, MaxConnectionsPerServer = Math.Max(64, segments.Length * 4) })
        using (var client = new HttpClient(handler))
        {
            client.Timeout = TimeSpan.FromMinutes(30);
            client.DefaultRequestHeaders.UserAgent.ParseAdd("WSM-FetchIPSW/1.0");

            var monitorCts = new CancellationTokenSource();
            var monitorTask = Task.Run(async () =>
            {
                long lastBytes = 0;
                double lastSec = 0;
                while (!monitorCts.Token.IsCancellationRequested)
                {
                    try { await Task.Delay(5000, monitorCts.Token); }
                    catch (TaskCanceledException) { break; }

                    long cur = Interlocked.Read(ref downloadedNow);
                    double sec = sw.Elapsed.TotalSeconds;
                    double dt = Math.Max(0.001, sec - lastSec);
                    double instantMiB = (cur - lastBytes) / dt / (1024.0 * 1024.0);
                    double avgMiB = cur / Math.Max(0.001, sec) / (1024.0 * 1024.0);
                    lastBytes = cur;
                    lastSec = sec;

                    long alreadyDone = totalSize - initialRemaining + cur;
                    double pct = (alreadyDone * 100.0) / totalSize;
                    long rem = Math.Max(0, totalSize - alreadyDone);
                    double etaSec = instantMiB > 0.05 ? (rem / (1024.0 * 1024.0)) / instantMiB : -1;
                    string eta = etaSec >= 0 ? TimeSpan.FromSeconds(etaSec).ToString(@"hh\:mm\:ss") : "--:--:--";

                    Console.WriteLine(string.Format(
                        "[fetch-ipsw] {0:F2}% ({1:F2} / {2:F2} GiB) | Speed: {3:F2} MiB/s (avg {4:F2} MiB/s) | ETA: {5}",
                        pct,
                        alreadyDone / (1024.0 * 1024.0 * 1024.0),
                        totalSize / (1024.0 * 1024.0 * 1024.0),
                        instantMiB,
                        avgMiB,
                        eta));

                    lock (stateLock)
                    {
                        try { saveState(segments); } catch { }
                    }
                }
            });

            var tasks = new Task[segments.Length];
            for (int i = 0; i < segments.Length; i++)
            {
                var seg = segments[i];
                tasks[i] = Task.Run(async () =>
                {
                    int attempt = 0;
                    byte[] buffer = new byte[256 * 1024];
                    while (true)
                    {
                        long startPos;
                        lock (stateLock) { startPos = seg.Current; }
                        if (startPos > seg.End) break;

                        int retryDelayMs = 0;
                        try
                        {
                            using (var req = new HttpRequestMessage(HttpMethod.Get, url))
                            {
                                req.Headers.Range = new RangeHeaderValue(startPos, seg.End);
                                using (var resp = await client.SendAsync(req, HttpCompletionOption.ResponseHeadersRead))
                                {
                                    if (resp.StatusCode != HttpStatusCode.PartialContent)
                                    {
                                        throw new IOException("Expected HTTP 206 Partial Content, got " + (int)resp.StatusCode);
                                    }
                                    using (var net = await resp.Content.ReadAsStreamAsync())
                                    using (var fs = new FileStream(destPath, FileMode.Open, FileAccess.Write, FileShare.ReadWrite, 256 * 1024, FileOptions.None))
                                    {
                                        fs.Seek(startPos, SeekOrigin.Begin);
                                        long pos = startPos;
                                        while (pos <= seg.End)
                                        {
                                            int want = (int)Math.Min(buffer.Length, seg.End - pos + 1);
                                            int n = await net.ReadAsync(buffer, 0, want);
                                            if (n <= 0)
                                            {
                                                if (pos <= seg.End)
                                                    throw new EndOfStreamException("Premature EOF on segment " + seg.Index);
                                                break;
                                            }
                                            await fs.WriteAsync(buffer, 0, n);
                                            pos += n;
                                            lock (stateLock) { seg.Current = pos; }
                                            Interlocked.Add(ref downloadedNow, n);
                                            attempt = 0;
                                        }
                                        await fs.FlushAsync();
                                    }
                                }
                            }
                            break;
                        }
                        catch (Exception ex)
                        {
                            attempt++;
                            if (attempt > 12)
                            {
                                throw new IOException(string.Format("Segment {0} failed after {1} retries: {2}", seg.Index, attempt, ex.Message), ex);
                            }
                            retryDelayMs = Math.Min(15000, 1000 * attempt);
                            Console.WriteLine(string.Format("[fetch-ipsw] Segment {0} transient error ({1}), retrying in {2}ms...", seg.Index, ex.Message, retryDelayMs));
                        }
                        if (retryDelayMs > 0)
                        {
                            await Task.Delay(retryDelayMs);
                        }
                    }
                    Interlocked.Decrement(ref activeWorkers);
                });
            }

            try
            {
                Task.WaitAll(tasks);
            }
            finally
            {
                monitorCts.Cancel();
                try { monitorTask.Wait(2000); } catch { }
                lock (stateLock)
                {
                    try { saveState(segments); } catch { }
                }
            }
        }
    }
}
"@

if ($ExpectedSize -le 0) {
    $ExpectedSize = [ParallelRangeDownloader]::ProbeLength($Url)
}

Write-Host "[fetch-ipsw] Target path: $DestPath"
Write-Host "[fetch-ipsw] Source URL : $Url"
Write-Host "[fetch-ipsw] Connections: $Connections"

[ParallelRangeDownloader+Segment[]]$Segments = $null

if (Test-Path -LiteralPath $StatePath) {
    $Saved = Get-Content -LiteralPath $StatePath -Raw | ConvertFrom-Json
    if ([int64]$Saved.total_size -eq $ExpectedSize -and $Saved.segments.Count -gt 0) {
        $List = New-Object System.Collections.Generic.List[ParallelRangeDownloader+Segment]
        foreach ($s in $Saved.segments) {
            $seg = New-Object ParallelRangeDownloader+Segment
            $seg.Index = [int]$s.index
            $seg.Start = [int64]$s.start
            $seg.Current = [int64]$s.current
            $seg.End = [int64]$s.end
            $List.Add($seg)
        }
        $Segments = $List.ToArray()
        Write-Host "[fetch-ipsw] Resuming from saved multi-range state ($($Segments.Length) segments)..."
    }
}

if (-not $Segments) {
    $PrefixBytes = [int64]0
    if (Test-Path -LiteralPath $DestPath) {
        $ExistingLen = (Get-Item -LiteralPath $DestPath).Length
        if ($ExistingLen -eq $ExpectedSize -and -not (Test-Path -LiteralPath $StatePath)) {
            $PrefixBytes = $ExpectedSize
            Write-Host "[fetch-ipsw] Existing file already matches target size ($ExpectedSize bytes). Skipping download."
        } elseif ($ExistingLen -gt 0 -and $ExistingLen -lt $ExpectedSize) {
            # Subtract 1 MiB safety tail from single-stream curl prefix in case of unaligned kill flush
            $PrefixBytes = [Math]::Max([int64]0, $ExistingLen - 1048576)
            Write-Host ("[fetch-ipsw] Preserving contiguous downloaded prefix: {0:N0} bytes ({1:F2} GiB)" -f `
                $PrefixBytes, ($PrefixBytes / 1GB))
        }
    }

    $Remaining = $ExpectedSize - $PrefixBytes
    if ($Remaining -le 0) {
        $seg = New-Object ParallelRangeDownloader+Segment
        $seg.Index = 0
        $seg.Start = 0
        $seg.Current = $ExpectedSize
        $seg.End = $ExpectedSize - 1
        $Segments = @($seg)
    } else {
        $ActualConns = [int][Math]::Min([int64]$Connections, $Remaining)
        $ChunkSize = [int64][Math]::Ceiling([double]$Remaining / $ActualConns)
        $List = New-Object System.Collections.Generic.List[ParallelRangeDownloader+Segment]
        for ($i = 0; $i -lt $ActualConns; $i++) {
            $sStart = $PrefixBytes + ($i * $ChunkSize)
            if ($sStart -ge $ExpectedSize) { break }
            $sEnd = [Math]::Min($ExpectedSize - 1, $sStart + $ChunkSize - 1)
            $seg = New-Object ParallelRangeDownloader+Segment
            $seg.Index = $i
            $seg.Start = $sStart
            $seg.Current = $sStart
            $seg.End = $sEnd
            $List.Add($seg)
        }
        $Segments = $List.ToArray()
    }
}

$SaveStateCallback = [Action[ParallelRangeDownloader+Segment[]]]{
    param($segs)
    $arr = foreach ($x in $segs) {
        [ordered]@{
            index   = $x.Index
            start   = $x.Start
            current = $x.Current
            end     = $x.End
        }
    }
    $obj = [ordered]@{
        url        = $Url
        total_size = $ExpectedSize
        segments   = @($arr)
    }
    $json = $obj | ConvertTo-Json -Depth 5
    [System.IO.File]::WriteAllText("$StatePath.tmp", $json, [System.Text.UTF8Encoding]::new($false))
    if (Test-Path -LiteralPath $StatePath) {
        Remove-Item -LiteralPath $StatePath -Force
    }
    Move-Item -LiteralPath "$StatePath.tmp" -Destination $StatePath -Force
}

[ParallelRangeDownloader]::DownloadSegments($Url, $DestPath, $ExpectedSize, $Segments, $SaveStateCallback)

if (Test-Path -LiteralPath $StatePath) {
    Remove-Item -LiteralPath $StatePath -Force
}

$FileInfo = Get-Item -LiteralPath $DestPath
Write-Host ("[fetch-ipsw] Download complete ({0:N0} bytes). Computing SHA-256 and SHA-1..." -f $FileInfo.Length)

$ActualSha256 = (Get-FileHash -LiteralPath $DestPath -Algorithm SHA256).Hash.ToLowerInvariant()
$ActualSha1 = (Get-FileHash -LiteralPath $DestPath -Algorithm SHA1).Hash.ToLowerInvariant()

if (-not [string]::IsNullOrWhiteSpace($ExpectedSha256)) {
    if ($ActualSha256 -ine $ExpectedSha256.Trim()) {
        throw "SHA-256 mismatch! Expected: $ExpectedSha256, Actual: $ActualSha256"
    }
    Write-Host "[fetch-ipsw] SHA-256 verified: $ActualSha256"
}

if (-not [string]::IsNullOrWhiteSpace($ExpectedSha1)) {
    if ($ActualSha1 -ine $ExpectedSha1.Trim()) {
        throw "SHA-1 mismatch! Expected: $ExpectedSha1, Actual: $ActualSha1"
    }
    Write-Host "[fetch-ipsw] SHA-1 verified: $ActualSha1"
}

$Manifest = [ordered]@{
    device         = $Device
    version        = if ($SelectedFirmware) { [string]$SelectedFirmware.version } else { $Version }
    build          = if ($SelectedFirmware) { [string]$SelectedFirmware.buildid } else { $Build }
    url            = $Url
    filename       = $FileName
    size_bytes     = [int64]$FileInfo.Length
    sha256         = $ActualSha256
    sha1           = $ActualSha1
    downloaded_utc = (Get-Date).ToUniversalTime().ToString("o")
}

$ManifestJson = $Manifest | ConvertTo-Json -Depth 4
[System.IO.File]::WriteAllText($ManifestPath, $ManifestJson, [System.Text.UTF8Encoding]::new($false))

Write-Host "[fetch-ipsw] Wrote metadata manifest: $ManifestPath"
Write-Host "[fetch-ipsw] Ready. Run:"
Write-Host "  cargo run -p wsm-fwprep --release -- install --ipsw `"$DestPath`" --out .\runtime-out"

param(
    [string]$ProjectRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
)

$ErrorActionPreference = "Stop"
$cli = Join-Path $ProjectRoot "build\FastSearchCLI.exe"
$gui = Join-Path $ProjectRoot "build\FastSearch.exe"
$benchDir = Join-Path $ProjectRoot "benchmarks"

if (-not (Test-Path $cli)) {
    throw "FastSearchCLI.exe not found at $cli. Build the project first."
}

function Get-Percentile {
    param([double[]]$Values, [double]$Pct)
    if (-not $Values -or $Values.Count -eq 0) { return 0.0 }
    $sorted = $Values | Sort-Object
    $idx = ($Pct / 100.0) * ($sorted.Count - 1)
    $lo = [math]::Floor($idx)
    $hi = [math]::Min($lo + 1, $sorted.Count - 1)
    $frac = $idx - $lo
    return [math]::Round($sorted[$lo] * (1.0 - $frac) + $sorted[$hi] * $frac, 3)
}

function Query-WindowsSystemIndex {
    param([object]$Conn, [string]$Query, [int]$Top = 8)
    $escaped = $Query.Replace("'", "''")
    $sql = "SELECT TOP $Top System.ItemName, System.ItemPathDisplay FROM SystemIndex WHERE System.FileName LIKE '%$escaped%'"
    $rs = New-Object -ComObject ADODB.Recordset
    $hits = @()
    $sw = [Diagnostics.Stopwatch]::StartNew()
    try {
        $rs.Open($sql, $Conn)
        while (-not $rs.EOF) {
            $hits += [PSCustomObject]@{
                name = [string]$rs.Fields.Item("System.ItemName").Value
                path = [string]$rs.Fields.Item("System.ItemPathDisplay").Value
            }
            $rs.MoveNext()
        }
    } catch {
        # Some characters/queries may throw in OLEDB; record empty
    } finally {
        $sw.Stop()
        try { if ($rs.State -ne 0) { $rs.Close() } } catch {}
    }
    return [PSCustomObject]@{
        elapsedMs = [math]::Round($sw.Elapsed.TotalMilliseconds, 3)
        hits = $hits
    }
}

Write-Host "=== FastSearch 4-Pillar Benchmark Suite ===" -ForegroundColor Cyan

# Open shared Windows Search OLEDB connection
$wConn = New-Object -ComObject ADODB.Connection
$wConn.Open("Provider=Search.CollatorDSO;Extended Properties='Application=Windows';")

# Snapshot Windows Start Apps catalog (same DisplayName source Windows Search indexes)
$startApps = @(Get-StartApps | ForEach-Object {
    [PSCustomObject]@{ Name = $_.Name; AppID = $_.AppID }
})

# ------------------------------------------------------------------
# PILLAR 1: ACCURACY & RANKING ("The Codex Test")
# ------------------------------------------------------------------
Write-Host "[1/4] Running Accuracy & Ranking benchmark (24 ground-truth queries)..." -ForegroundColor Yellow
$accSpecs = Get-Content (Join-Path $benchDir "accuracy_queries.json") -Raw | ConvertFrom-Json
$accQueryFile = Join-Path $env:TEMP "fs_acc_queries.txt"
($accSpecs | ForEach-Object { $_.query }) -join "`n" | Set-Content -Path $accQueryFile -Encoding UTF8

$fsAccRaw = & $cli --bench-queries $accQueryFile
$fsAcc = $fsAccRaw | ConvertFrom-Json
Remove-Item $accQueryFile -Force -ErrorAction SilentlyContinue

$accRows = @()
$fsTop1 = 0; $fsTop3 = 0; $fsMrrSum = 0.0; $fsCliHijack = 0
$winTop1 = 0; $winTop3 = 0; $winMrrSum = 0.0; $winCliHijack = 0

for ($i = 0; $i -lt $accSpecs.Count; $i++) {
    $spec = $accSpecs[$i]
    $q = $spec.query
    $rx = $spec.expectedRegex
    $fsItem = $fsAcc.results[$i]

    # Evaluate FastSearch merged top list
    $fsRank = 0
    $fsTopName = "(none)"
    $fsTopBadge = ""
    if ($fsItem.topMerged.Count -gt 0) {
        $fsTopName = "$($fsItem.topMerged[0].name) [$($fsItem.topMerged[0].badge)]"
        $fsTopBadge = $fsItem.topMerged[0].appKind
        if ($spec.forbidTop1Cli -and $fsItem.topMerged[0].appKind -eq "cli") {
            $fsCliHijack++
        }
        for ($r = 0; $r -lt $fsItem.topMerged.Count; $r++) {
            $cand = "$($fsItem.topMerged[$r].name) $($fsItem.topMerged[$r].subtitle)"
            if ($cand -match $rx -and -not ($spec.forbidTop1Cli -and $fsItem.topMerged[$r].appKind -eq "cli")) {
                $fsRank = $r + 1
                break
            }
        }
    }
    if ($fsRank -eq 1) { $fsTop1++ }
    if ($fsRank -ge 1 -and $fsRank -le 3) { $fsTop3++ }
    if ($fsRank -gt 0) { $fsMrrSum += (1.0 / $fsRank) }

    # Evaluate Windows native catalog (StartApps DisplayName + SystemIndex OLEDB)
    $winCandidates = @()
    foreach ($sa in $startApps) {
        if ($sa.Name -like "*$q*") {
            $winCandidates += [PSCustomObject]@{ name = $sa.Name; detail = $sa.AppID; isCli = $false; rankKey = if ($sa.Name -like "$q*") { 1 } else { 2 } }
        }
    }
    $winCandidates = @($winCandidates | Sort-Object rankKey, { $_.name.Length })
    $wIdx = Query-WindowsSystemIndex -Conn $wConn -Query $q -Top 8
    foreach ($h in $wIdx.hits) {
        $isCliBin = ($h.name -match '\.exe$' -and $h.path -match '\\bin\\|\\Scripts\\|\\WindowsApps\\')
        $winCandidates += [PSCustomObject]@{ name = $h.name; detail = $h.path; isCli = $isCliBin; rankKey = 3 }
    }

    $winRank = 0
    $winTopName = "(none)"
    if ($winCandidates.Count -gt 0) {
        $winTopName = $winCandidates[0].name
        if ($spec.forbidTop1Cli -and $winCandidates[0].isCli) {
            $winCliHijack++
        }
        for ($r = 0; $r -lt [math]::Min(10, $winCandidates.Count); $r++) {
            $cand = "$($winCandidates[$r].name) $($winCandidates[$r].detail)"
            if ($cand -match $rx -and -not ($spec.forbidTop1Cli -and $winCandidates[$r].isCli)) {
                $winRank = $r + 1
                break
            }
        }
    }
    if ($winRank -eq 1) { $winTop1++ }
    if ($winRank -ge 1 -and $winRank -le 3) { $winTop3++ }
    if ($winRank -gt 0) { $winMrrSum += (1.0 / $winRank) }

    $accRows += [PSCustomObject]@{
        query = $q
        category = $spec.category
        fastSearchTop1 = $fsTopName
        fastSearchRank = $fsRank
        fastSearchMs = $fsItem.elapsedMs
        windowsTop1 = $winTopName
        windowsRank = $winRank
        windowsMs = $wIdx.elapsedMs
        note = $spec.note
    }
}

$nAcc = $accSpecs.Count
$accuracySummary = [PSCustomObject]@{
    totalQueries = $nAcc
    fastSearch = [PSCustomObject]@{
        top1Count = $fsTop1
        top1Pct = [math]::Round(100.0 * $fsTop1 / $nAcc, 1)
        top3Pct = [math]::Round(100.0 * $fsTop3 / $nAcc, 1)
        mrr = [math]::Round($fsMrrSum / $nAcc, 3)
        cliHijacks = $fsCliHijack
    }
    windowsSearch = [PSCustomObject]@{
        top1Count = $winTop1
        top1Pct = [math]::Round(100.0 * $winTop1 / $nAcc, 1)
        top3Pct = [math]::Round(100.0 * $winTop3 / $nAcc, 1)
        mrr = [math]::Round($winMrrSum / $nAcc, 3)
        cliHijacks = $winCliHijack
    }
    rows = $accRows
}

# ------------------------------------------------------------------
# PILLAR 2: LIVE FRESHNESS ("The New Download Test")
# ------------------------------------------------------------------
Write-Host "[2/4] Running Live Freshness benchmark (Create -> Rename -> Delete)..." -ForegroundColor Yellow
$fsFresh = (& $cli --bench-freshness) | ConvertFrom-Json

$winFreshFolders = @(
    @{ label = "Downloads"; path = (Join-Path $env:USERPROFILE "Downloads") },
    @{ label = "Desktop"; path = (Join-Path $env:USERPROFILE "Desktop") },
    @{ label = "AppData\Local\Programs"; path = (Join-Path $env:LOCALAPPDATA "Programs") }
)

$winFreshResults = @()
$seed = Get-Random -Minimum 10000 -Maximum 99999
foreach ($tf in $winFreshFolders) {
    if (-not (Test-Path $tf.path)) { continue }
    $seed++
    $stem1 = "winbench_$seed"
    $stem2 = "${stem1}_ren"
    $f1 = Join-Path $tf.path "$stem1.pdf"
    $f2 = Join-Path $tf.path "$stem2.pdf"

    $cMs = -1.0; $rMs = -1.0; $dMs = -1.0
    $timeoutMs = 15000

    try {
        $sw = [Diagnostics.Stopwatch]::StartNew()
        Set-Content -Path $f1 -Value "Windows Search freshness test" -Encoding ASCII
        while ($sw.ElapsedMilliseconds -lt $timeoutMs) {
            $res = Query-WindowsSystemIndex -Conn $wConn -Query $stem1 -Top 5
            if ($res.hits.Count -gt 0) {
                $cMs = [math]::Round($sw.Elapsed.TotalMilliseconds, 1)
                break
            }
            Start-Sleep -Milliseconds 150
        }

        if ($cMs -ge 0) {
            $swR = [Diagnostics.Stopwatch]::StartNew()
            Rename-Item -Path $f1 -NewName "$stem2.pdf" -Force
            while ($swR.ElapsedMilliseconds -lt $timeoutMs) {
                $resNew = Query-WindowsSystemIndex -Conn $wConn -Query $stem2 -Top 5
                $resOld = Query-WindowsSystemIndex -Conn $wConn -Query "$stem1.pdf" -Top 5
                if ($resNew.hits.Count -gt 0 -and $resOld.hits.Count -eq 0) {
                    $rMs = [math]::Round($swR.Elapsed.TotalMilliseconds, 1)
                    break
                }
                Start-Sleep -Milliseconds 150
            }

            $swD = [Diagnostics.Stopwatch]::StartNew()
            Remove-Item -Path $f2 -Force -ErrorAction SilentlyContinue
            while ($swD.ElapsedMilliseconds -lt $timeoutMs) {
                $resDel = Query-WindowsSystemIndex -Conn $wConn -Query $stem2 -Top 5
                if ($resDel.hits.Count -eq 0) {
                    $dMs = [math]::Round($swD.Elapsed.TotalMilliseconds, 1)
                    break
                }
                Start-Sleep -Milliseconds 150
            }
        }
    } finally {
        Remove-Item -Path $f1 -Force -ErrorAction SilentlyContinue
        Remove-Item -Path $f2 -Force -ErrorAction SilentlyContinue
    }

    $winFreshResults += [PSCustomObject]@{
        folder = $tf.label
        path = $tf.path
        createMs = $cMs
        renameMs = $rMs
        deleteMs = $dMs
        timeoutMs = $timeoutMs
    }
}

# ------------------------------------------------------------------
# PILLAR 3: LATENCY DISTRIBUTION (200 queries) + ARENA ABLATION
# ------------------------------------------------------------------
Write-Host "[3/4] Running Latency (200 queries) + Flat-Arena Ablation + Windows Search OLEDB..." -ForegroundColor Yellow
$baseTerms = @(
    "codex","fastsearch","readme","cmake","config","index","search","engine","window","launcher",
    "icon","cache","settings","profile","backup","report","invoice","resume","notes","project",
    "package","json","yaml","toml","sqlite","python","node","react","next","script",
    "main","types","utils","string","header","build","release","debug","test","bench",
    "display","sound","network","wifi","bluetooth","power","battery","update","firewall","disk",
    "calc","chrome","terminal","vscode","code","git","docker","claude","chatgpt","openai",
    "document","download","desktop","picture","video","music","photo","screenshot","archive","zip",
    "pdf","docx","xlsx","pptx","csv","log","txt","md","cpp","hpp",
    "env","path","driver","service","registry","task","event","monitor","clean","remote",
    "client","server","api","auth","token","schema","model","route","store","hook"
)
$workload = @()
foreach ($t in $baseTerms) { $workload += $t }
# Add 100 prefix, extension, and multi-token queries for a rich 200-query distribution
$extraTerms = @(
    ".pdf",".cpp",".json",".md",".exe",".lnk",".py",".ts",".tsx",".svg",
    "app indexer","file indexer","search engine","pe inspector","ui window","fast search","build release","start menu","control panel","task manager",
    "co","ca","di","en","fi","fl","in","la","ma","no",
    "pa","pe","pr","re","se","st","te","ui","vs","wi",
    "cod","cal","dis","env","fil","fas","ind","lau","mai","not",
    "pac","pro","rea","sea","set","ter","win","doc","dow","des",
    "cmakelists","frecency","settings_catalog","pe_inspector","icon_cache","string_utils","cli_main","flat_entry","index.bin","config.ini",
    "openai codex","visual studio","windows terminal","google chrome","device manager","disk management","event viewer","resource monitor","power options","default apps",
    "src cpp","assets ico","build exe","doc collector","t3 code","local appdata","program files","system32","powershell","explorer",
    "readme md","agents md","package json","tsconfig json","cargo toml","requirements txt","dockerfile","gitignore","makefile","license"
)
foreach ($t in $extraTerms) { $workload += $t }

$latQueryFile = Join-Path $env:TEMP "fs_lat_queries.txt"
$workload -join "`n" | Set-Content -Path $latQueryFile -Encoding UTF8
$fsLat = (& $cli --bench-latency $latQueryFile) | ConvertFrom-Json
Remove-Item $latQueryFile -Force -ErrorAction SilentlyContinue

# Windows Search OLEDB latency on 60 representative queries from the exact same workload
$winLatSamples = @()
for ($i = 0; $i -lt 60; $i++) {
    $q = $workload[$i]
    $r = Query-WindowsSystemIndex -Conn $wConn -Query $q -Top 8
    $winLatSamples += $r.elapsedMs
}
$winLatSummary = [PSCustomObject]@{
    count = $winLatSamples.Count
    meanMs = [math]::Round(($winLatSamples | Measure-Object -Average).Average, 3)
    p50Ms = Get-Percentile -Values $winLatSamples -Pct 50
    p95Ms = Get-Percentile -Values $winLatSamples -Pct 95
    p99Ms = Get-Percentile -Values $winLatSamples -Pct 99
    maxMs = Get-Percentile -Values $winLatSamples -Pct 100
}

# Unindexed disk-walk baseline (3 sample queries across Desktop + Documents + Downloads)
$walkRoots = @("Desktop","Documents","Downloads") | ForEach-Object { Join-Path $env:USERPROFILE $_ } | Where-Object { Test-Path $_ }
$walkSamples = @()
foreach ($wq in @("fastsearch","codex","pe_inspector")) {
    $swW = [Diagnostics.Stopwatch]::StartNew()
    $null = Get-ChildItem -Path $walkRoots -Recurse -ErrorAction SilentlyContinue | Where-Object { $_.Name -like "*$wq*" } | Select-Object -First 8
    $swW.Stop()
    $walkSamples += [math]::Round($swW.Elapsed.TotalMilliseconds, 1)
}
$walkBaseline = [PSCustomObject]@{
    scope = "Desktop + Documents + Downloads only (subset of disk)"
    samplesMs = $walkSamples
    medianMs = Get-Percentile -Values $walkSamples -Pct 50
}

$wConn.Close()

# ------------------------------------------------------------------
# PILLAR 4: COLD START & RESOURCE FOOTPRINT (RAM + IDLE CPU)
# ------------------------------------------------------------------
Write-Host "[4/4] Running Cold-Start Cache (5 trials) & Live Resource Footprint..." -ForegroundColor Yellow
$cold = (& $cli --bench-coldload 5) | ConvertFrom-Json
$cacheFile = Join-Path $env:LOCALAPPDATA "FastSearch\index.bin"
$cacheMb = if (Test-Path $cacheFile) { [math]::Round((Get-Item $cacheFile).Length / 1MB, 2) } else { 0.0 }

# Measure Windows Search processes live
$winProcs = @(Get-Process -Name SearchHost, SearchIndexer, SearchProtocolHost, SearchFilterHost -ErrorAction SilentlyContinue)
$winWsMb = [math]::Round((($winProcs | Measure-Object WorkingSet64 -Sum).Sum) / 1MB, 1)
$winPrivMb = [math]::Round((($winProcs | Measure-Object PrivateMemorySize64 -Sum).Sum) / 1MB, 1)
$winProcList = @($winProcs | ForEach-Object {
    [PSCustomObject]@{
        name = $_.Name
        pid = $_.Id
        workingSetMb = [math]::Round($_.WorkingSet64 / 1MB, 1)
        privateMb = [math]::Round($_.PrivateMemorySize64 / 1MB, 1)
    }
})

# Measure FastSearch.exe live (launch briefly in background, wait until settled, sample 6s idle CPU, stop cleanly)
Stop-Process -Name FastSearch -Force -ErrorAction SilentlyContinue
$fsProc = Start-Process -FilePath $gui -ArgumentList "--background" -PassThru
Start-Sleep -Seconds 5
$fsWsMb = 0.0; $fsPrivMb = 0.0; $fsIdleCpuPct = 0.0
if (-not $fsProc.HasExited) {
    $p1 = Get-Process -Id $fsProc.Id
    $cpu1 = $p1.TotalProcessorTime.TotalSeconds
    $tStart = Get-Date
    Start-Sleep -Seconds 6
    $p2 = Get-Process -Id $fsProc.Id
    $cpu2 = $p2.TotalProcessorTime.TotalSeconds
    $wall = ((Get-Date) - $tStart).TotalSeconds
    $fsWsMb = [math]::Round($p2.WorkingSet64 / 1MB, 1)
    $fsPrivMb = [math]::Round($p2.PrivateMemorySize64 / 1MB, 1)
    $fsIdleCpuPct = [math]::Round(100.0 * ($cpu2 - $cpu1) / ($wall * [Environment]::ProcessorCount), 3)
    Stop-Process -Id $fsProc.Id -Force -ErrorAction SilentlyContinue
}

$cpuInfo = (Get-CimInstance Win32_Processor | Select-Object -First 1)
$osInfo = (Get-CimInstance Win32_OperatingSystem)
$ramGb = [math]::Round($osInfo.TotalVisibleMemorySize / 1MB, 1)

$results = [PSCustomObject]@{
    timestamp = (Get-Date).ToString("yyyy-MM-dd HH:mm:ss zzz")
    system = [PSCustomObject]@{
        os = "$($osInfo.Caption) ($($osInfo.Version))"
        cpu = $cpuInfo.Name.Trim()
        logicalCores = [Environment]::ProcessorCount
        ramGb = $ramGb
        binarySizeKb = [math]::Round((Get-Item $gui).Length / 1KB, 1)
        indexCacheMb = $cacheMb
    }
    accuracy = $accuracySummary
    freshness = [PSCustomObject]@{
        fastSearch = $fsFresh.folders
        windowsSearch = $winFreshResults
    }
    latency = [PSCustomObject]@{
        entryCount = $fsLat.entryCount
        fastSearchFull = $fsLat.fullEngine
        ablation = $fsLat.ablation
        windowsSearchOledb = $winLatSummary
        unindexedDiskWalk = $walkBaseline
    }
    coldStart = $cold
    resources = [PSCustomObject]@{
        fastSearch = [PSCustomObject]@{
            workingSetMb = $fsWsMb
            privateMb = $fsPrivMb
            idleCpuPct = $fsIdleCpuPct
            networkCallsPerQuery = 0
        }
        windowsSearch = [PSCustomObject]@{
            totalWorkingSetMb = $winWsMb
            totalPrivateMb = $winPrivMb
            processes = $winProcList
            networkCallsPerQuery = "Bing/WebView2 enabled by default"
        }
    }
}

$outJson = Join-Path $benchDir "results.json"
$results | ConvertTo-Json -Depth 10 | Set-Content -Path $outJson -Encoding UTF8
Write-Host "`nSaved benchmark results to $outJson" -ForegroundColor Green

# Print concise executive summary
Write-Host "`n=== EXECUTIVE SUMMARY ===" -ForegroundColor Cyan
Write-Host ("Indexed:          {0:N0} files+folders, {1} apps, {2} settings" -f $fsLat.entryCount, $fsLat.appCount, $fsLat.settingCount)
Write-Host ("Accuracy Top-1:   FastSearch {0}% (MRR {1}, {2} CLI hijacks) vs Windows {3}% (MRR {4}, {5} CLI hijacks)" -f `
    $accuracySummary.fastSearch.top1Pct, $accuracySummary.fastSearch.mrr, $accuracySummary.fastSearch.cliHijacks, `
    $accuracySummary.windowsSearch.top1Pct, $accuracySummary.windowsSearch.mrr, $accuracySummary.windowsSearch.cliHijacks)
Write-Host ("Query Latency:    FastSearch p50={0}ms p95={1}ms p99={2}ms | Windows OLEDB p50={3}ms p95={4}ms p99={5}ms | Unindexed Walk={6}ms" -f `
    $fsLat.fullEngine.p50Ms, $fsLat.fullEngine.p95Ms, $fsLat.fullEngine.p99Ms, `
    $winLatSummary.p50Ms, $winLatSummary.p95Ms, $winLatSummary.p99Ms, $walkBaseline.medianMs)
Write-Host ("Arena Ablation:   Flat Arena p50={0}ms p95={1}ms ({2:N1} MB) vs Naive Vector p50={3}ms p95={4}ms ({5:N1} MB)" -f `
    $fsLat.ablation.flatArena.p50Ms, $fsLat.ablation.flatArena.p95Ms, ($fsLat.ablation.flatBytes / 1MB), `
    $fsLat.ablation.naiveVector.p50Ms, $fsLat.ablation.naiveVector.p95Ms, ($fsLat.ablation.naiveBytes / 1MB))
Write-Host ("Cold Start:       Fresh Scan={0}ms vs Disk Cache={1}ms (p50, {2} MB cache)" -f `
    $cold.freshBuildMs, $cold.coldP50Ms, $cacheMb)
Write-Host ("Memory Footprint: FastSearch={0} MB WS ({1} MB Private, {2}% idle CPU) vs Windows Search={3} MB WS ({4} MB Private)" -f `
    $fsWsMb, $fsPrivMb, $fsIdleCpuPct, $winWsMb, $winPrivMb)

param(
    [Parameter(Mandatory = $true)]
    [string] $Plugin
)

$ErrorActionPreference = 'Stop'
$e2eRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $e2eRoot '..\..')).Path
$pairs = Get-Content (Join-Path $e2eRoot 'pairs.json') -Raw | ConvertFrom-Json

if (-not ($pairs.plugins.PSObject.Properties.Name -contains $Plugin)) {
    throw "pairs.json has no plugins.$Plugin entry"
}

$spec = $pairs.plugins.$Plugin
$composeFile = Join-Path $e2eRoot "$Plugin\docker-compose.yml"
if (-not (Test-Path $composeFile)) {
    throw "Missing compose file: $composeFile"
}

$netapp = Join-Path $repoRoot 'communication-plugin-samples\kafka\server\netapp.dll'
$calculator = Join-Path $e2eRoot 'callees\python\calculator.py'
$ggRoot = Join-Path $e2eRoot '.gg'
$workRoot = Join-Path $ggRoot "work\$Plugin"
$started = @()

function Stop-StartedGateways {
    foreach ($proc in $started) {
        if ($proc -and -not $proc.HasExited) {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        }
    }
}

function Get-GatewayAssetName {
    $arch = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture
    $archName = if ($arch -eq 'Arm64') { 'arm64' } else { 'amd64' }
    $osName = 'windows'
    if ($env:OS -ne 'Windows_NT') {
        $uname = (& uname -s).ToLowerInvariant()
        if ($uname -like 'linux*') { $osName = 'linux' }
        elseif ($uname -like 'darwin*') { $osName = 'macos' }
        else { throw "Unsupported OS: $uname" }
    }
    if ($osName -eq 'macos' -and $archName -eq 'amd64') {
        return 'gg_macos_x86_64.tar.gz'
    }
    $extension = if ($osName -eq 'windows') { 'zip' } else { 'tar.gz' }
    return "gg_${osName}_${archName}.$extension"
}

function Install-Gateway {
    $headers = @{
        'User-Agent' = 'graftcode-plugin-e2e'
        'Accept' = 'application/vnd.github+json'
    }
    if ($env:GITHUB_TOKEN) {
        $headers['Authorization'] = "Bearer $env:GITHUB_TOKEN"
    }
    $release = Invoke-RestMethod -Headers $headers -Uri 'https://api.github.com/repos/grft-dev/graftcode-gateway/releases/latest'
    $assetNames = @($release.assets | ForEach-Object { $_.name })
    $wanted = Get-GatewayAssetName
    if ($assetNames -notcontains $wanted) {
        throw "Latest graftcode-gateway release does not contain '$wanted'. Assets: $($assetNames -join ', ')"
    }

    $cache = Join-Path $ggRoot 'cache'
    New-Item -ItemType Directory -Force -Path $cache | Out-Null
    $archive = Join-Path $cache $wanted
    if (-not (Test-Path $archive)) {
        $url = "https://github.com/grft-dev/graftcode-gateway/releases/latest/download/$wanted"
        Invoke-WebRequest -Uri $url -OutFile $archive
    }

    $extract = Join-Path $ggRoot 'gateway'
    if (Test-Path $extract) {
        Remove-Item -Recurse -Force $extract
    }
    New-Item -ItemType Directory -Force -Path $extract | Out-Null
    if ($archive.EndsWith('.zip')) {
        Expand-Archive -Path $archive -DestinationPath $extract -Force
    }
    else {
        tar -xzf $archive -C $extract
    }

    $gg = Get-ChildItem -Path $extract -Recurse -File | Where-Object { $_.Name -eq 'gg' -or $_.Name -eq 'gg.exe' } | Select-Object -First 1
    if (-not $gg) {
        throw "Archive $wanted did not contain gg"
    }
    return $gg.FullName
}

function Find-PluginLibrary {
    $buildDir = Join-Path $repoRoot ((Join-Path $spec.pluginDir 'build'))
    if (-not (Test-Path $buildDir)) {
        throw "Plugin build directory not found: $buildDir. Build $($spec.pluginStem) before e2e."
    }
    $names = @(
        "$($spec.pluginStem).dll",
        "$($spec.pluginStem).DLL",
        "lib$($spec.pluginStem).so",
        "lib$($spec.pluginStem).dylib"
    )
    $found = Get-ChildItem -Path $buildDir -Recurse -File | Where-Object { $names -contains $_.Name } | Select-Object -First 1
    if (-not $found) {
        throw "Built $($spec.pluginStem) library was not found under $buildDir"
    }
    return $found.FullName
}

function Test-UsablePythonRuntime {
    param([string] $DllPath)
    if (-not $DllPath -or -not (Test-Path -LiteralPath $DllPath)) {
        return $false
    }
    $root = Split-Path -Parent $DllPath
    return (Test-Path -LiteralPath (Join-Path $root 'Lib\encodings')) -or (Test-Path -LiteralPath (Join-Path $root 'lib\encodings'))
}

function Resolve-PythonRuntimePath {
    if (Test-UsablePythonRuntime $env:HYPERTUBE_PYTHON_RUNTIME_PATH) {
        return $env:HYPERTUBE_PYTHON_RUNTIME_PATH
    }
    $dirs = @()
    if ($env:LOCALAPPDATA) {
        $dirs += (Join-Path $env:LOCALAPPDATA 'Programs\Python')
    }
    $dirs += 'C:\Python*'
    if ($env:ProgramFiles) {
        $dirs += (Join-Path $env:ProgramFiles 'Python*')
    }
    $dll = Get-ChildItem -Path $dirs -Filter 'python3*.dll' -File -Recurse -Depth 2 -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^python3\d+\.dll$' -and (Test-UsablePythonRuntime $_.FullName) } |
        Sort-Object @{ Expression = { if ($_.Name -match 'python(\d+)') { [int] $Matches[1] } else { 0 } }; Descending = $true } |
        Select-Object -First 1
    if (-not $dll) {
        throw 'Python runtime library python3XX.dll was not found. Install Python 3 or set HYPERTUBE_PYTHON_RUNTIME_PATH.'
    }
    return $dll.FullName
}

function Wait-TcpPort {
    param([string] $HostName, [int] $Port, [string] $Label)
    $deadline = (Get-Date).AddSeconds(120)
    while ((Get-Date) -lt $deadline) {
        $client = $null
        try {
            $client = New-Object System.Net.Sockets.TcpClient
            $client.Connect($HostName, $Port)
            return
        }
        catch {
            Start-Sleep -Milliseconds 250
        }
        finally {
            if ($client) { $client.Dispose() }
        }
    }
    throw "$Label did not accept TCP on ${HostName}:${Port}"
}

function Wait-BeanstalkWatcher {
    param([string] $HostName, [int] $Port, [string] $Tube)
    $deadline = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $deadline) {
        $client = $null
        try {
            $client = New-Object System.Net.Sockets.TcpClient
            $client.ReceiveTimeout = 2000
            $client.SendTimeout = 2000
            $client.Connect($HostName, $Port)
            $stream = $client.GetStream()
            $payload = [Text.Encoding]::ASCII.GetBytes("stats-tube $Tube`r`n")
            $stream.Write($payload, 0, $payload.Length)
            $buffer = New-Object byte[] 4096
            $count = $stream.Read($buffer, 0, $buffer.Length)
            if ($count -gt 0) {
                $text = [Text.Encoding]::ASCII.GetString($buffer, 0, $count)
                if ($text -match 'current-watching:\s+(\d+)' -and [int]$Matches[1] -ge 1) {
                    return
                }
            }
        }
        catch {
        }
        finally {
            if ($client) { $client.Dispose() }
        }
        Start-Sleep -Milliseconds 250
    }
    throw "Beanstalk tube $Tube has no watcher on ${HostName}:${Port}"
}

function Read-RedisLine {
    param($Stream)
    $bytes = New-Object System.Collections.Generic.List[byte]
    while ($true) {
        $next = $Stream.ReadByte()
        if ($next -lt 0) {
            throw "Redis closed the connection"
        }
        if ($next -eq 13) {
            $lf = $Stream.ReadByte()
            if ($lf -ne 10) {
                throw "Redis response is missing LF"
            }
            return [Text.Encoding]::ASCII.GetString($bytes.ToArray())
        }
        $bytes.Add([byte] $next)
    }
}

function Get-BullBlockedClientCount {
    param([string] $HostName, [int] $Port)
    $client = $null
    try {
        $client = New-Object System.Net.Sockets.TcpClient
        $client.ReceiveTimeout = 5000
        $client.SendTimeout = 5000
        $client.Connect($HostName, $Port)
        $stream = $client.GetStream()
        $command = [Text.Encoding]::ASCII.GetBytes("*2`r`n`$6`r`nCLIENT`r`n`$4`r`nLIST`r`n")
        $stream.Write($command, 0, $command.Length)
        $prefix = $stream.ReadByte()
        if ($prefix -eq 45) {
            throw ("CLIENT LIST failed: " + (Read-RedisLine -Stream $stream))
        }
        if ($prefix -ne 36) {
            throw "CLIENT LIST returned an unexpected response"
        }
        $length = [int] (Read-RedisLine -Stream $stream)
        if ($length -lt 0) {
            return 0
        }
        $buffer = New-Object byte[] $length
        $got = 0
        while ($got -lt $length) {
            $read = $stream.Read($buffer, $got, $length - $got)
            if ($read -le 0) {
                throw "Redis closed the connection"
            }
            $got += $read
        }
        $null = $stream.ReadByte()
        $null = $stream.ReadByte()
        $text = [Text.Encoding]::ASCII.GetString($buffer)
        $blocked = 0
        foreach ($line in ($text -split "`n")) {
            if ($line -match '(^|\s)flags=\S*b\S*(\s|$)' -and $line -match '(^|\s)cmd=blpop(\s|$)') {
                $blocked++
            }
        }
        return $blocked
    }
    finally {
        if ($client) { $client.Dispose() }
    }
}

function Wait-BullConsumers {
    param([string] $HostName, [int] $Port, [int] $Expected)
    $deadline = (Get-Date).AddSeconds(60)
    $blocked = 0
    while ((Get-Date) -lt $deadline) {
        try {
            $blocked = Get-BullBlockedClientCount -HostName $HostName -Port $Port
            if ($blocked -ge $Expected) {
                return
            }
        }
        catch {
        }
        Start-Sleep -Milliseconds 250
    }
    throw "Bull has $blocked blocked BLPOP clients on ${HostName}:${Port}, expected $Expected"
}

function Get-ActivemqConsumerCount {
    param([string] $Text, [string] $Queue)
    $rows = New-Object System.Collections.Generic.List[object]
    $current = $null
    foreach ($line in ($Text -split "`r?`n")) {
        if ($line -notmatch '^\|') {
            continue
        }
        $parts = $line.Split('|')
        if ($parts.Length -lt 3) {
            continue
        }
        $cells = @($parts[1..($parts.Length - 2)])
        $isNew = $cells[0] -match '^\S'
        if (-not $isNew -and $null -ne $current) {
            for ($i = 0; $i -lt [Math]::Min($current.Count, $cells.Count); $i++) {
                $extra = $cells[$i].Trim()
                if ($extra) {
                    $current[$i] = [string] $current[$i] + $extra
                }
            }
            continue
        }
        if ($null -ne $current) {
            $rows.Add($current)
        }
        $trimmed = @()
        foreach ($cell in $cells) {
            $trimmed += $cell.Trim()
        }
        $current = $trimmed
    }
    if ($null -ne $current) {
        $rows.Add($current)
    }
    if ($rows.Count -eq 0) {
        return 0
    }
    $headers = @($rows[0] | ForEach-Object { ($_ -replace '\s', '') })
    $index = [array]::IndexOf($headers, 'CONSUMERCOUNT')
    if ($index -lt 0) {
        return 0
    }
    $wanted = @($Queue, "/queue/$Queue")
    for ($rowIndex = 1; $rowIndex -lt $rows.Count; $rowIndex++) {
        $name = [string] $rows[$rowIndex][0]
        if ($wanted -contains $name) {
            $count = 0
            if ([int]::TryParse([string] $rows[$rowIndex][$index], [ref] $count)) {
                return $count
            }
        }
    }
    return 0
}

function Wait-ActivemqConsumers {
    param([string] $ComposeFile, [string[]] $Queues)
    $deadline = (Get-Date).AddSeconds(60)
    $lastText = ''
    while ((Get-Date) -lt $deadline) {
        $previous = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        $failed = $false
        try {
            $output = & docker compose -f $ComposeFile exec -T activemq /var/lib/artemis-instance/bin/artemis queue stat --user admin --password admin 2>&1
            $lastText = (($output | ForEach-Object { "$_" }) -join "`n").Trim()
            if ($LASTEXITCODE -ne 0) {
                $failed = $true
            }
        }
        catch {
            $lastText = $_.Exception.Message
            $failed = $true
        }
        finally {
            $ErrorActionPreference = $previous
        }
        if (-not $failed) {
            $ready = $true
            foreach ($queue in $Queues) {
                if ((Get-ActivemqConsumerCount -Text $lastText -Queue $queue) -lt 1) {
                    $ready = $false
                    break
                }
            }
            if ($ready) {
                return
            }
        }
        Start-Sleep -Seconds 2
    }
    throw "ActiveMQ queues [$($Queues -join ', ')] have no consumer. Last queue stat:`n$lastText"
}

function Get-LogTail {
    param([string] $Path, [int] $Lines = 40)
    if (-not (Test-Path -LiteralPath $Path)) {
        return "(missing $Path)"
    }
    $content = Get-Content -LiteralPath $Path -Tail $Lines -ErrorAction SilentlyContinue
    if (-not $content) {
        return "(empty $Path)"
    }
    return ($content -join "`n")
}

function Wait-CrossbarRegistration {
    param([string] $WorkDir, [string] $Procedure)
    $stdoutLog = Join-Path $WorkDir 'gg-stdout.log'
    $stderrLog = Join-Path $WorkDir 'gg-stderr.log'
    $needle = "Crossbar consumer registered $Procedure"
    $deadline = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $deadline) {
        if (Test-Path -LiteralPath $stdoutLog) {
            $text = Get-Content -LiteralPath $stdoutLog -Raw -ErrorAction SilentlyContinue
            if ($text -and $text.Contains($needle)) {
                return
            }
        }
        Start-Sleep -Milliseconds 250
    }
    $stdoutTail = Get-LogTail -Path $stdoutLog
    $stderrTail = Get-LogTail -Path $stderrLog
    throw "Crossbar procedure $Procedure was not registered. Last gg stdout:`n$stdoutTail`nLast gg stderr:`n$stderrTail"
}

function Wait-MalamuteOffer {
    param([string] $WorkDir, [string] $Service)
    $stdoutLog = Join-Path $WorkDir 'gg-stdout.log'
    $stderrLog = Join-Path $WorkDir 'gg-stderr.log'
    $needle = "Malamute service offered $Service"
    $deadline = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $deadline) {
        if (Test-Path -LiteralPath $stdoutLog) {
            $text = Get-Content -LiteralPath $stdoutLog -Raw -ErrorAction SilentlyContinue
            if ($text -and $text.Contains($needle)) {
                return
            }
        }
        Start-Sleep -Milliseconds 250
    }
    $stdoutTail = Get-LogTail -Path $stdoutLog
    $stderrTail = Get-LogTail -Path $stderrLog
    throw "Malamute service $Service was not offered. Last gg stdout:`n$stdoutTail`nLast gg stderr:`n$stderrTail"
}

function ConvertTo-PluginJson {
    param($Base, $Overlay, [string] $Name, $TimeoutMs)
    $map = [ordered]@{
        name = $Name
        rpcTimeoutMs = [int] $TimeoutMs
    }
    foreach ($prop in @($Base, $Overlay)) {
        if (-not $prop) { continue }
        foreach ($entry in $prop.PSObject.Properties) {
            $map[$entry.Name] = $entry.Value
        }
    }
    return ($map | ConvertTo-Json -Compress)
}

$callerLibraryReady = $false
$previousPath = $null
$previousLibraryPath = $null

try {
    docker compose -f $composeFile up -d
    if ($null -ne $spec.plugin.port) {
        $brokerHost = [string] $spec.plugin.host
        $brokerPort = [int] $spec.plugin.port
        $deadline = (Get-Date).AddSeconds(60)
        $ready = $false
        while ((Get-Date) -lt $deadline) {
            $client = $null
            try {
                $client = New-Object System.Net.Sockets.TcpClient
                $client.Connect($brokerHost, $brokerPort)
                $ready = $true
                break
            }
            catch {
                Start-Sleep -Seconds 1
            }
            finally {
                if ($client) { $client.Dispose() }
            }
        }
        if (-not $ready) {
            throw "Broker did not accept TCP on ${brokerHost}:${brokerPort}"
        }
    }

    $ggExe = Install-Gateway
    $library = Find-PluginLibrary
    $pluginConfigName = [string] $spec.pluginStem
    $timeoutMs = if ($spec.rpcTimeoutMs) { $spec.rpcTimeoutMs } else { 30000 }

    $callees = @(
        @{
            Name = 'netcore'
            Module = $netapp
            Runtime = $null
            Port = 18110
            HttpPort = 18111
            Target = $pairs.netcore
        },
        @{
            Name = 'python'
            Module = $calculator
            Runtime = 'python'
            Port = 18112
            HttpPort = 18113
            Target = $pairs.python
        }
    )

    if (-not (Test-UsablePythonRuntime $env:HYPERTUBE_PYTHON_RUNTIME_PATH)) {
        $env:HYPERTUBE_PYTHON_RUNTIME_PATH = Resolve-PythonRuntimePath
    }
    Write-Host "Python runtime: $env:HYPERTUBE_PYTHON_RUNTIME_PATH"

    $clientConfigs = @{}
    foreach ($callee in $callees) {
        $dir = Join-Path $workRoot $callee.Name
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        Copy-Item $ggExe (Join-Path $dir (Split-Path $ggExe -Leaf)) -Force
        Copy-Item $library (Join-Path $dir (Split-Path $library -Leaf)) -Force
        Copy-Item $callee.Module (Join-Path $dir (Split-Path $callee.Module -Leaf)) -Force
        $overlay = $spec.callees.($callee.Name)
        $json = ConvertTo-PluginJson -Base $spec.plugin -Overlay $overlay -Name $pluginConfigName -TimeoutMs $timeoutMs
        [System.IO.File]::WriteAllText((Join-Path $dir 'pluginconfig.json'), $json)

        $clientDir = Join-Path $workRoot 'clients'
        New-Item -ItemType Directory -Force -Path $clientDir | Out-Null
        $wrapped = @{
            configurations = @{
                "$($callee.Target.initializeRc)" = @{
                    plugin = ($json | ConvertFrom-Json)
                }
            }
        } | ConvertTo-Json -Depth 6
        $clientPath = Join-Path $clientDir "$($callee.Name).json"
        [System.IO.File]::WriteAllText($clientPath, $wrapped)
        $clientConfigs[$callee.Name] = $clientPath

        $moduleName = Split-Path $callee.Module -Leaf
        $argumentList = @($moduleName, '--port', "$($callee.Port)", '--httpport', "$($callee.HttpPort)", '--config', 'pluginconfig.json', '--GMA=0', '--GSMU=0', '--GV=0')
        if ($callee.Runtime) {
            $argumentList += @('--runtime', $callee.Runtime)
        }
        $stdoutLog = Join-Path $dir 'gg-stdout.log'
        $stderrLog = Join-Path $dir 'gg-stderr.log'
        Remove-Item $stdoutLog, $stderrLog -ErrorAction SilentlyContinue
        $started += Start-Process -FilePath (Join-Path $dir (Split-Path $ggExe -Leaf)) -ArgumentList $argumentList -WorkingDirectory $dir -PassThru -RedirectStandardOutput $stdoutLog -RedirectStandardError $stderrLog
    }

    Copy-Item $library (Join-Path $clientDir (Split-Path $library -Leaf)) -Force
    $previousPath = $env:PATH
    $previousLibraryPath = $env:LD_LIBRARY_PATH
    $env:PATH = "$clientDir;$env:PATH"
    if ([string]::IsNullOrEmpty($previousLibraryPath)) {
        $env:LD_LIBRARY_PATH = $clientDir
    }
    else {
        $env:LD_LIBRARY_PATH = "$clientDir`:$previousLibraryPath"
    }
    $callerLibraryReady = $true

    foreach ($callee in $callees) {
        Wait-TcpPort -HostName '127.0.0.1' -Port $callee.Port -Label "Gateway $($callee.Name)"
        $overlay = $spec.callees.($callee.Name)
        if ($overlay -and ($overlay.PSObject.Properties.Name -contains 'tube')) {
            $brokerHost = if ($spec.plugin.host) { [string] $spec.plugin.host } else { '127.0.0.1' }
            $brokerPort = if ($spec.plugin.port) { [int] $spec.plugin.port } else { 11300 }
            Wait-BeanstalkWatcher -HostName $brokerHost -Port $brokerPort -Tube ([string] $overlay.tube)
        }
        if ($overlay -and ($overlay.PSObject.Properties.Name -contains 'procedure')) {
            Wait-CrossbarRegistration -WorkDir (Join-Path $workRoot $callee.Name) -Procedure ([string] $overlay.procedure)
        }
        if ($overlay -and ($overlay.PSObject.Properties.Name -contains 'service')) {
            Wait-MalamuteOffer -WorkDir (Join-Path $workRoot $callee.Name) -Service ([string] $overlay.service)
        }
    }

    $queueCalleeCount = @($callees | Where-Object {
        $overlay = $spec.callees.($_.Name)
        $overlay -and ($overlay.PSObject.Properties.Name -contains 'requestQueue')
    }).Count
    if ($queueCalleeCount -gt 0) {
        $brokerHost = if ($spec.plugin.host) { [string] $spec.plugin.host } else { '127.0.0.1' }
        $brokerPort = if ($spec.plugin.port) { [int] $spec.plugin.port } else { 6379 }
        Wait-BullConsumers -HostName $brokerHost -Port $brokerPort -Expected $queueCalleeCount
    }

    if ($Plugin -eq 'activemq') {
        $activemqQueues = @($callees | ForEach-Object {
            $overlay = $spec.callees.($_.Name)
            if ($overlay -and ($overlay.PSObject.Properties.Name -contains 'queue')) {
                [string] $overlay.queue
            }
        } | Where-Object { $_ })
        if ($activemqQueues.Count -gt 0) {
            Wait-ActivemqConsumers -ComposeFile $composeFile -Queues $activemqQueues
        }
    }

    $runs = @(
        @{ Caller = 'dotnet'; Callee = 'netcore' },
        @{ Caller = 'java'; Callee = 'netcore' },
        @{ Caller = 'node'; Callee = 'python' }
    )

    foreach ($run in $runs) {
        $target = if ($run.Callee -eq 'python') { $pairs.python } else { $pairs.netcore }
        $configPath = $clientConfigs[$run.Callee]
        if ($spec.PSObject.Properties.Name -contains 'callerGroupIds') {
            $groupMap = $spec.callerGroupIds
            if ($groupMap.PSObject.Properties.Name -contains $run.Caller) {
                $clientDoc = Get-Content -Raw -Path $configPath | ConvertFrom-Json
                $rcKey = [string] $target.initializeRc
                $clientDoc.configurations.$rcKey.plugin.groupId = [string] $groupMap.($run.Caller)
                $configPath = Join-Path (Split-Path $configPath -Parent) "$($run.Caller)-$($run.Callee).json"
                [System.IO.File]::WriteAllText($configPath, ($clientDoc | ConvertTo-Json -Depth 6))
            }
        }
        $argList = @($configPath, $target.initializeRc, $target.type, $target.method, $target.invocation, "$($pairs.expected)")
        Write-Host "pair $($run.Caller) -> $($run.Callee) ($($target.type).$($target.method))"
        switch ($run.Caller) {
            'dotnet' {
                Push-Location $clientDir
                try {
                    & dotnet run --project (Join-Path $e2eRoot 'callers\dotnet') -- @argList
                }
                finally {
                    Pop-Location
                }
            }
            'java' {
                Push-Location $clientDir
                try {
                    & mvn -q -f (Join-Path $e2eRoot 'callers\java\pom.xml') compile exec:java "-Dexec.args=$($argList -join ' ')"
                }
                finally {
                    Pop-Location
                }
            }
            'node' {
                $nodeDir = Join-Path $e2eRoot 'callers\node'
                Push-Location $nodeDir
                try {
                    if (-not (Test-Path 'node_modules\hypertube-nodejs-sdk') -or -not (Test-Path 'node_modules\hypertube-binaries')) {
                        npm install --silent
                    }
                }
                finally {
                    Pop-Location
                }
                Push-Location $clientDir
                try {
                    & node (Join-Path $nodeDir 'caller.mjs') @argList
                }
                finally {
                    Pop-Location
                }
            }
        }
        if ($LASTEXITCODE -ne 0) {
            throw "$($run.Caller) -> $($run.Callee) failed with exit code $LASTEXITCODE"
        }
    }
}
finally {
    if ($callerLibraryReady) {
        $env:PATH = $previousPath
        if ($null -eq $previousLibraryPath) {
            Remove-Item Env:LD_LIBRARY_PATH -ErrorAction SilentlyContinue
        }
        else {
            $env:LD_LIBRARY_PATH = $previousLibraryPath
        }
    }
    Stop-StartedGateways
}

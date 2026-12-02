<#
.SYNOPSIS
    Runs an Unreal project that uses the Rally Here plugins headless and drives it from a terminal through
    the RallyHereAgentBridge HTTP endpoint. Every subcommand prints one compact JSON document on stdout.
    See the README.md of the RallyHereAgentBridge plugin.

.DESCRIPTION
    The project is taken from -Project, the RH_AGENT_PROJECT environment variable, or the single .uproject
    found in the current directory or one of its parents. The engine is taken from -EngineDir, the
    RH_ENGINE_DIR environment variable, or the Engine directory this script is installed under.

.EXAMPLE
    rh-agent.ps1 start -Project C:\Projects\MyGame\MyGame.uproject -Login my-test-player
    rh-agent.ps1 api GET /config/v1/time/utc
    rh-agent.ps1 call GameInstance.ConfigSubsystem RefreshServerTimeCache
    rh-agent.ps1 test RHAutomation.Live
    rh-agent.ps1 stop
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)][string]$Command = 'help',
    [Parameter(Position = 1)][string]$Arg1,
    [Parameter(Position = 2)][string]$Arg2,
    [Parameter(Position = 3)][string]$Arg3,

    # Instance selection. Use different names to run a client and a server side by side.
    [string]$Name = 'default',

    # start
    [Alias('Env')][string]$Environment,
    [string]$Login,
    [int]$Port = 0,
    [switch]$Server,
    [string]$Map,
    [string[]]$ExtraArgs,

    # requests
    # -Body takes inline JSON, -BodyFile a path to a JSON file (avoids shell quoting problems).
    [string]$Body,
    [string]$BodyFile,
    [string]$Query,
    [string]$Auth,
    [int]$Player = 0,
    [int]$Timeout = 0,
    [switch]$Getters,
    [switch]$NoRedact,

    # events / logs
    [long]$Since = 0,
    [int]$Wait = 0,
    [int]$Limit = 0,
    [string]$Category,
    [string]$Contains,
    [string]$Verbosity,
    [string]$Type,
    [int]$Tail = 50,
    [string]$Pattern,

    [switch]$Force,

    # Project and engine. See the description for the defaults.
    [string]$Project,
    [string]$EngineDir,

    # build
    [string]$Target,
    [string]$Platform = 'Win64',
    [string]$Configuration = 'Development'
)

Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)

if ($BodyFile) { $Body = Get-Content -Raw -Path $BodyFile }

$ScriptName = 'rh-agent.ps1'
$FirstPort = 28080

# Walks up from a directory and returns the first one for which the test script block returns something.
function Find-Upward([string]$StartDir, [scriptblock]$Test) {
    $dir = $StartDir
    while ($dir) {
        $found = & $Test $dir
        if ($found) { return $found }
        $parent = Split-Path -Parent $dir
        if (-not $parent -or $parent -eq $dir) { break }
        $dir = $parent
    }
    return $null
}

function Resolve-Project {
    $candidate = $Project
    if (-not $candidate) { $candidate = $env:RH_AGENT_PROJECT }
    if ($candidate) {
        if (-not (Test-Path $candidate -PathType Leaf)) { return $null }
        return (Resolve-Path $candidate).Path
    }
    return (Find-Upward (Get-Location).Path {
        param($dir)
        $projects = @(Get-ChildItem -Path $dir -Filter '*.uproject' -File -ErrorAction SilentlyContinue)
        if ($projects.Count -eq 1) { return $projects[0].FullName }
        return $null
    })
}

function Resolve-EngineDir {
    $candidate = $EngineDir
    if (-not $candidate) { $candidate = $env:RH_ENGINE_DIR }
    if ($candidate) { return $candidate }
    # Works when the plugin is installed somewhere under <Engine>/Plugins.
    return (Find-Upward $PSScriptRoot {
        param($dir)
        if (Test-Path (Join-Path $dir 'Build\BatchFiles\Build.bat')) { return $dir }
        return $null
    })
}

$UProject = Resolve-Project
$EngineDir = Resolve-EngineDir
$StateDir = $null
if ($UProject) { $StateDir = Join-Path (Split-Path -Parent $UProject) 'Saved\AgentBridge' }

# ---------------------------------------------------------------------------------------------------------
# JSON output. Bridge responses are passed through verbatim (wrapped in a RawJson marker) instead of being
# parsed and re-serialized, so nothing is lost or reshaped by PowerShell's JSON cmdlets.
# ---------------------------------------------------------------------------------------------------------

function New-RawJson([string]$Json) {
    if ([string]::IsNullOrWhiteSpace($Json)) { return $null }
    return [pscustomobject]@{ PSTypeName = 'RawJson'; Json = $Json.Trim() }
}

function ConvertTo-JsonString([string]$Text) {
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    foreach ($ch in $Text.ToCharArray()) {
        $code = [int]$ch
        if ($ch -eq '"') { [void]$sb.Append('\"') }
        elseif ($ch -eq '\') { [void]$sb.Append('\\') }
        elseif ($code -eq 10) { [void]$sb.Append('\n') }
        elseif ($code -eq 13) { [void]$sb.Append('\r') }
        elseif ($code -eq 9) { [void]$sb.Append('\t') }
        elseif ($code -lt 32 -or $code -gt 126) { [void]$sb.Append('\u' + $code.ToString('x4')) }
        else { [void]$sb.Append($ch) }
    }
    [void]$sb.Append('"')
    return $sb.ToString()
}

function ConvertTo-CompactJson($Value) {
    if ($null -eq $Value) { return 'null' }
    if ($Value -is [pscustomobject] -and $Value.PSObject.TypeNames -contains 'RawJson') { return $Value.Json }
    if ($Value -is [bool]) { if ($Value) { return 'true' } else { return 'false' } }
    if ($Value -is [string]) { return (ConvertTo-JsonString $Value) }
    if ($Value -is [int] -or $Value -is [long] -or $Value -is [double] -or $Value -is [decimal] -or $Value -is [single]) {
        return ([System.Convert]::ToString($Value, [System.Globalization.CultureInfo]::InvariantCulture))
    }
    if ($Value -is [System.Collections.IDictionary]) {
        $parts = New-Object System.Collections.Generic.List[string]
        foreach ($key in $Value.Keys) {
            $parts.Add((ConvertTo-JsonString ([string]$key)) + ':' + (ConvertTo-CompactJson $Value[$key]))
        }
        return '{' + ($parts -join ',') + '}'
    }
    if ($Value -is [System.Collections.IEnumerable]) {
        $parts = New-Object System.Collections.Generic.List[string]
        foreach ($item in $Value) { $parts.Add((ConvertTo-CompactJson $item)) }
        return '[' + ($parts -join ',') + ']'
    }
    return (ConvertTo-JsonString ([string]$Value))
}

function Write-Result($Value, [int]$ExitCode = 0) {
    [Console]::Out.WriteLine((ConvertTo-CompactJson $Value))
    exit $ExitCode
}

function Write-Failure([string]$Message, [int]$ExitCode = 1, $Extra = $null) {
    $result = [ordered]@{ ok = $false; error = $Message }
    if ($Extra) { foreach ($key in $Extra.Keys) { $result[$key] = $Extra[$key] } }
    Write-Result $result $ExitCode
}

function Assert-Project {
    if (-not $UProject) {
        Write-Failure 'no project: pass -Project <path to .uproject>, set RH_AGENT_PROJECT, or run from inside the project directory' 2
    }
}

function Assert-EngineFile([string]$RelativePath) {
    if (-not $EngineDir) { Write-Failure 'no engine: pass -EngineDir <path to Engine> or set RH_ENGINE_DIR' 2 }
    $path = Join-Path $EngineDir $RelativePath
    if (-not (Test-Path $path)) { Write-Failure ($RelativePath + ' not found under ' + $EngineDir + ' (set -EngineDir or RH_ENGINE_DIR)') 2 }
    return $path
}

# ---------------------------------------------------------------------------------------------------------
# Instance state
# ---------------------------------------------------------------------------------------------------------

function Get-StatePath([string]$InstanceName) { return (Join-Path $StateDir ($InstanceName + '.json')) }

function Read-State([string]$InstanceName) {
    $path = Get-StatePath $InstanceName
    if (-not (Test-Path $path)) { return $null }
    try { return (Get-Content -Raw -Path $path | ConvertFrom-Json) } catch { return $null }
}

function Test-InstanceAlive($State) {
    if ($null -eq $State) { return $false }
    $process = Get-Process -Id $State.pid -ErrorAction SilentlyContinue
    return ($null -ne $process -and $process.ProcessName -like 'UnrealEditor*')
}

function Get-RunningState([string]$InstanceName) {
    $state = Read-State $InstanceName
    if (Test-InstanceAlive $state) { return $state }
    return $null
}

function Get-RequiredState {
    $state = Get-RunningState $Name
    if ($null -eq $state) {
        Write-Failure ("no running instance named '" + $Name + "' (run: " + $ScriptName + " start)") 3
    }
    return $state
}

function Get-FreePort {
    for ($candidate = $FirstPort; $candidate -lt ($FirstPort + 50); $candidate++) {
        try {
            $listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, $candidate)
            $listener.Start()
            $listener.Stop()
            return $candidate
        } catch { }
    }
    throw 'no free loopback port found'
}

# ---------------------------------------------------------------------------------------------------------
# Bridge HTTP client
# ---------------------------------------------------------------------------------------------------------

Add-Type -AssemblyName System.Net.Http

function Invoke-Bridge([int]$BridgePort, [string]$Method, [string]$Path, [string]$JsonBody, [int]$TimeoutSeconds = 100) {
    $handler = New-Object System.Net.Http.HttpClientHandler
    $handler.UseProxy = $false
    $client = New-Object System.Net.Http.HttpClient($handler)
    $client.Timeout = [TimeSpan]::FromSeconds($TimeoutSeconds)
    try {
        $request = New-Object System.Net.Http.HttpRequestMessage((New-Object System.Net.Http.HttpMethod($Method)), ('http://127.0.0.1:' + $BridgePort + $Path))
        $request.Headers.ConnectionClose = $true
        if ($Method -ne 'GET') {
            if (-not $JsonBody) { $JsonBody = '{}' }
            $request.Content = New-Object System.Net.Http.StringContent($JsonBody, [System.Text.Encoding]::UTF8, 'application/json')
        }
        $response = $client.SendAsync($request).GetAwaiter().GetResult()
        $text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
        return [pscustomobject]@{ Reached = $true; Status = [int]$response.StatusCode; Text = $text; Error = $null }
    } catch {
        $message = $_.Exception.Message
        if ($_.Exception.InnerException) { $message = $_.Exception.InnerException.Message }
        return [pscustomobject]@{ Reached = $false; Status = 0; Text = $null; Error = $message }
    } finally {
        $client.Dispose()
    }
}

# Sends a request to the named running instance and prints the bridge response verbatim.
function Send-AndPrint([string]$Method, [string]$Path, [string]$JsonBody, [int]$TimeoutSeconds = 100) {
    $state = Get-RequiredState
    $response = Invoke-Bridge $state.port $Method $Path $JsonBody $TimeoutSeconds
    if (-not $response.Reached) {
        Write-Failure ('bridge request failed: ' + $response.Error) 1 @{ port = $state.port }
    }
    [Console]::Out.WriteLine($response.Text.Trim())
    if ($response.Status -ge 400) { exit 1 }
    exit 0
}

function ConvertTo-QueryString($Pairs) {
    $parts = @()
    foreach ($key in $Pairs.Keys) {
        $value = $Pairs[$key]
        if ($null -ne $value -and ([string]$value) -ne '' -and ([string]$value) -ne '0') {
            $parts += ([Uri]::EscapeDataString([string]$key) + '=' + [Uri]::EscapeDataString([string]$value))
        }
    }
    if ($parts.Count -eq 0) { return '' }
    return '?' + ($parts -join '&')
}

# Builds a JSON object body from an ordered dictionary, skipping null values.
function New-Body($Fields) {
    $body = [ordered]@{}
    foreach ($key in $Fields.Keys) {
        if ($null -ne $Fields[$key]) { $body[$key] = $Fields[$key] }
    }
    return (ConvertTo-CompactJson $body)
}

function Get-TimeoutOr([int]$Default) { if ($Timeout -gt 0) { return $Timeout } else { return $Default } }

# URL paths may be given without the leading slash. Git Bash (MSYS) rewrites arguments that start with '/'
# into Windows paths ("/config/v1/kv" becomes "C:/Program Files/Git/config/v1/kv"), so from bash either
# write "config/v1/kv" or set MSYS_NO_PATHCONV=1.
function ConvertTo-UrlPath([string]$Path) {
    if ($Path -match '^[A-Za-z]:[\\/]') {
        Write-Failure ("'" + $Path + "' looks like a path rewritten by Git Bash, pass the URL path without its leading slash or set MSYS_NO_PATHCONV=1") 2
    }
    if (-not $Path.StartsWith('/')) { return '/' + $Path }
    return $Path
}

# ---------------------------------------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------------------------------------

function Invoke-Build {
    if (-not $Force) {
        foreach ($file in @(Get-ChildItem -Path $StateDir -Filter '*.json' -ErrorAction SilentlyContinue)) {
            $state = Read-State $file.BaseName
            if (Test-InstanceAlive $state) {
                Write-Failure ("instance '" + $file.BaseName + "' is running and has the game DLLs loaded, stop it first") 1
            }
        }
    }

    New-Item -ItemType Directory -Force -Path $StateDir | Out-Null
    $log = Join-Path $StateDir 'build.log'
    $buildBat = Assert-EngineFile 'Build\BatchFiles\Build.bat'

    $buildTarget = $Target
    if (-not $buildTarget) { $buildTarget = [System.IO.Path]::GetFileNameWithoutExtension($UProject) + 'Editor' }

    $started = Get-Date
    # -WaitMutex: wait for any other build that uses the same engine instead of failing.
    $commandLine = '""' + $buildBat + '" ' + $buildTarget + ' ' + $Platform + ' ' + $Configuration + ' -project="' + $UProject + '" -WaitMutex -NoHotReload > "' + $log + '" 2>&1"'
    $process = Start-Process -FilePath 'cmd.exe' -ArgumentList ('/c ' + $commandLine) -WindowStyle Hidden -PassThru -Wait
    $seconds = [int]((Get-Date) - $started).TotalSeconds

    $errors = @()
    if (Test-Path $log) {
        $errors = @(Select-String -Path $log -Pattern '(: error |: fatal error |^ERROR:|Unhandled exception)' | Select-Object -First 30 | ForEach-Object { $_.Line.Trim() })
    }
    $ok = ($process.ExitCode -eq 0)
    $exit = 0
    if (-not $ok) { $exit = 1 }
    Write-Result ([ordered]@{ ok = $ok; target = $buildTarget; platform = $Platform; configuration = $Configuration; exitCode = $process.ExitCode; seconds = $seconds; log = $log; errors = $errors }) $exit
}

# Launches an instance and waits for its bridge. Returns the state object, or calls Write-Failure.
function Start-Instance([string]$InstanceName) {
    $existing = Get-RunningState $InstanceName
    if ($null -ne $existing) {
        Write-Failure ("instance '" + $InstanceName + "' is already running") 1 @{ pid = $existing.pid; port = $existing.port }
    }

    $exe = Assert-EngineFile 'Binaries\Win64\UnrealEditor-Cmd.exe'

    New-Item -ItemType Directory -Force -Path $StateDir | Out-Null
    $log = Join-Path $StateDir ($InstanceName + '.log')
    $stdoutLog = Join-Path $StateDir ($InstanceName + '.stdout.log')
    $stderrLog = Join-Path $StateDir ($InstanceName + '.stderr.log')
    foreach ($old in @($log, $stdoutLog, $stderrLog)) { if (Test-Path $old) { Remove-Item -Force $old } }

    $bridgePort = $Port
    if ($bridgePort -le 0) { $bridgePort = Get-FreePort }

    # Without -Environment the project's configured default environment is used, without -Map its default
    # map. On a dedicated server the SDK picks the server client credentials of the environment itself.
    $role = 'client'
    if ($Server) { $role = 'dedicated_server' }
    $environmentId = $Environment
    if (-not $environmentId) { $environmentId = '' }

    $arguments = @('"' + $UProject + '"')
    if ($Map) { $arguments += $Map }
    if ($Server) { $arguments += '-server' } else { $arguments += '-game' }
    $arguments += @('-nullrhi', '-nosound', '-unattended', '-nosplash', '-nopause', '-notraceserver', '-stdout', '-FullStdOutLogOutput',
        ('-abslog="' + $log + '"'), ('-rh.agentbridge=' + $bridgePort))
    if ($environmentId) { $arguments += ('-rh.env=' + $environmentId) }
    if ($Login) { $arguments += @('-AUTH_LOGIN=' + $Login, '-RHAutomationLiveLogin=' + $Login) }
    if ($ExtraArgs) { $arguments += $ExtraArgs }

    # No stdout/stderr redirection on purpose: redirecting makes Start-Process create the child with inherited
    # handles, so the long-lived process would keep the caller's output pipe open and "start | something" (or
    # any harness that reads this script's stdout to EOF) would hang until the instance exits. -abslog has
    # the full log.
    $process = Start-Process -FilePath $exe -ArgumentList ($arguments -join ' ') -WindowStyle Hidden -PassThru

    $state = [ordered]@{
        name = $InstanceName; pid = $process.Id; port = $bridgePort; role = $role; environment = $environmentId
        log = $log; startedAt = (Get-Date).ToString('o')
    }
    Set-Content -Path (Get-StatePath $InstanceName) -Value (ConvertTo-CompactJson $state) -Encoding ASCII

    # Wait for the bridge. A cold start compiles nothing but can still take a while loading the editor modules.
    $deadline = (Get-Date).AddSeconds((Get-TimeoutOr 600))
    $ready = $false
    while ((Get-Date) -lt $deadline) {
        if ($process.HasExited) { break }
        $response = Invoke-Bridge $bridgePort 'GET' '/status' $null 5
        if ($response.Reached -and $response.Status -eq 200) { $ready = $true; break }
        Start-Sleep -Milliseconds 1000
    }

    if (-not $ready) {
        $tailLines = @()
        if (Test-Path $log) { $tailLines = @(Get-Content -Path $log -Tail 25) }
        elseif (Test-Path $stdoutLog) { $tailLines = @(Get-Content -Path $stdoutLog -Tail 25) }
        if ($process.HasExited) {
            Remove-Item -Force (Get-StatePath $InstanceName) -ErrorAction SilentlyContinue
            Write-Failure 'the process exited before the agent bridge came up' 1 @{ exitCode = $process.ExitCode; log = $log; logTail = $tailLines }
        }
        Write-Failure 'timed out waiting for the agent bridge (the process is still running, use stop -Force to kill it)' 1 @{ pid = $process.Id; port = $bridgePort; log = $log; logTail = $tailLines }
    }

    return [pscustomobject]$state
}

function Stop-Instance([string]$InstanceName) {
    $state = Read-State $InstanceName
    if (-not (Test-InstanceAlive $state)) {
        Remove-Item -Force (Get-StatePath $InstanceName) -ErrorAction SilentlyContinue
        return [ordered]@{ ok = $true; stopped = $false; how = 'not_running' }
    }

    $how = 'killed'
    $process = Get-Process -Id $state.pid -ErrorAction SilentlyContinue
    if (-not $Force) {
        $response = Invoke-Bridge $state.port 'POST' '/quit' '{}' 10
        if ($response.Reached -and $process.WaitForExit((Get-TimeoutOr 60) * 1000)) { $how = 'quit' }
    }
    if ($how -eq 'killed') {
        Stop-Process -Id $state.pid -Force -ErrorAction SilentlyContinue
        [void]$process.WaitForExit(15000)
    }

    $stillRunning = ($null -ne (Get-Process -Id $state.pid -ErrorAction SilentlyContinue))
    if (-not $stillRunning) { Remove-Item -Force (Get-StatePath $InstanceName) -ErrorAction SilentlyContinue }
    return [ordered]@{ ok = (-not $stillRunning); stopped = (-not $stillRunning); how = $how; pid = $state.pid; log = $state.log }
}

function Invoke-Login([int]$BridgePort, [string]$LoginId) {
    $body = New-Body ([ordered]@{ player = $Player; id = $LoginId; timeout = (Get-TimeoutOr 60) })
    return (Invoke-Bridge $BridgePort 'POST' '/login' $body ((Get-TimeoutOr 60) + 15))
}

if ($Command.ToLowerInvariant() -ne 'help') { Assert-Project }

switch ($Command.ToLowerInvariant()) {

    'help' {
        Write-Result ([ordered]@{
            usage = ($ScriptName + ' <command> [args] [-Name <instance>] [-Project <.uproject>] [-EngineDir <Engine dir>]')
            commands = [ordered]@{
                build = 'build [-Target <ProjectName>Editor] [-Platform Win64] [-Configuration Development]  Build a target (waits for other builds on the same engine).'
                start = 'start [-Server] [-Environment <id>] [-Login <anon id>] [-Port n] [-Map m] [-ExtraArgs ...]  Launch headless, wait for the bridge, print its port.'
                stop = 'stop [-Force]  Ask the instance to quit, kill it if it does not.'
                status = 'Process state plus the bridge /status document.'
                exec = 'exec "<console command>"'
                login = 'login <anon id> [-Player 0]   (logout: logout [-Player 0])'
                api = 'api <METHOD> <path> [-Query "a=b&c=d"] [-Body <json>] [-Auth auto|player|instance|none]'
                subsystems = 'subsystems [<target>]  List callable Rally Here objects, or the functions of one.'
                object = 'object <target> [-Getters]  Dump the reflected properties (and pure getter results) of an object.'
                call = 'call <target> <function> [-Body <json args object>]  Invoke a BlueprintCallable function and wait for its delegate.'
                events = 'events [-Since n] [-Wait s] [-Limit n] [-Category c] [-Contains t] [-Verbosity Warning] [-Type log|event]'
                test = 'test <filter>  Run automation tests in the running instance, or in a temporary one. Exit code 1 on failure.'
                logs = 'logs [-Tail n] [-Pattern <regex>]'
                raw = 'raw <GET|POST> <bridge path> [-Body <json>]'
            }
        })
    }

    'build' { Invoke-Build }

    'start' {
        $state = Start-Instance $Name
        $result = [ordered]@{
            ok = $true; name = $state.name; pid = $state.pid; port = $state.port; url = ('http://127.0.0.1:' + $state.port)
            role = $state.role; environment = $state.environment; log = $state.log
        }
        $exit = 0
        if ($Login -and -not $Server) {
            $loginResponse = Invoke-Login $state.port $Login
            if ($loginResponse.Reached) { $result['login'] = New-RawJson $loginResponse.Text } else { $result['login'] = [ordered]@{ error = $loginResponse.Error } }
            if (-not $loginResponse.Reached -or $loginResponse.Status -ge 400 -or $loginResponse.Text -notmatch '"success":true') { $result['ok'] = $false; $exit = 1 }
        }
        $statusResponse = Invoke-Bridge $state.port 'GET' '/status' $null 10
        if ($statusResponse.Reached) { $result['status'] = New-RawJson $statusResponse.Text }
        Write-Result $result $exit
    }

    'stop' {
        $result = Stop-Instance $Name
        $exit = 0
        if (-not $result.ok) { $exit = 1 }
        Write-Result $result $exit
    }

    'status' {
        $state = Read-State $Name
        if (-not (Test-InstanceAlive $state)) {
            Write-Result ([ordered]@{ ok = $true; running = $false; name = $Name }) 3
        }
        $result = [ordered]@{ ok = $true; running = $true; name = $Name; pid = $state.pid; port = $state.port; log = $state.log; bridgeReachable = $false }
        $response = Invoke-Bridge $state.port 'GET' '/status' $null 10
        if ($response.Reached -and $response.Status -eq 200) {
            $result['bridgeReachable'] = $true
            $result['status'] = New-RawJson $response.Text
        } else {
            $result['ok'] = $false
            $result['error'] = 'the process is running but the bridge did not answer'
        }
        Write-Result $result
    }

    'exec' {
        if (-not $Arg1) { Write-Failure 'usage: exec "<console command>"' 2 }
        Send-AndPrint 'POST' '/exec' (New-Body ([ordered]@{ command = $Arg1 }))
    }

    'login' {
        $loginId = $Arg1
        if (-not $loginId) { $loginId = $Login }
        if (-not $loginId) { Write-Failure 'usage: login <anonymous id>' 2 }
        $state = Get-RequiredState
        $response = Invoke-Login $state.port $loginId
        if (-not $response.Reached) { Write-Failure ('bridge request failed: ' + $response.Error) 1 }
        [Console]::Out.WriteLine($response.Text.Trim())
        if ($response.Status -ge 400 -or $response.Text -notmatch '"success":true') { exit 1 }
        exit 0
    }

    'logout' {
        Send-AndPrint 'POST' '/logout' (New-Body ([ordered]@{ player = $Player }))
    }

    'api' {
        if (-not $Arg1 -or -not $Arg2) { Write-Failure 'usage: api <METHOD> <path> [-Query "a=b"] [-Body <json>] [-Auth auto|player|instance|none]' 2 }
        $path = ConvertTo-UrlPath $Arg2
        if ($Query) {
            $separator = '?'
            if ($path.Contains('?')) { $separator = '&' }
            $path = $path + $separator + $Query.TrimStart('?')
        }
        $fields = [ordered]@{ method = $Arg1.ToUpperInvariant(); path = $path; player = $Player }
        if ($Auth) { $fields['auth'] = $Auth }
        if ($Timeout -gt 0) { $fields['timeout'] = $Timeout }
        if ($NoRedact) { $fields['redact'] = $false }
        if ($Body) { $fields['body'] = New-RawJson $Body }
        Send-AndPrint 'POST' '/api' (New-Body $fields) ((Get-TimeoutOr 30) * 2 + 20)
    }

    'subsystems' {
        Send-AndPrint 'GET' ('/subsystems' + (ConvertTo-QueryString ([ordered]@{ target = $Arg1 }))) $null
    }

    'object' {
        if (-not $Arg1) { Write-Failure 'usage: object <target> [-Getters]' 2 }
        $pairs = [ordered]@{ target = $Arg1 }
        if ($Getters) { $pairs['getters'] = '1' }
        if ($NoRedact) { $pairs['redact'] = 'false' }
        Send-AndPrint 'GET' ('/object' + (ConvertTo-QueryString $pairs)) $null
    }

    'call' {
        if (-not $Arg1 -or -not $Arg2) { Write-Failure 'usage: call <target> <function> [-Body <json args object>]' 2 }
        $fields = [ordered]@{ target = $Arg1; function = $Arg2 }
        if ($Body) { $fields['args'] = New-RawJson $Body }
        if ($Timeout -gt 0) { $fields['timeout'] = $Timeout }
        if ($NoRedact) { $fields['redact'] = $false }
        Send-AndPrint 'POST' '/call' (New-Body $fields) ((Get-TimeoutOr 30) + 15)
    }

    'events' {
        $pairs = [ordered]@{ since = $Since; wait = $Wait; limit = $Limit; category = $Category; contains = $Contains; verbosity = $Verbosity; type = $Type }
        Send-AndPrint 'GET' ('/events' + (ConvertTo-QueryString $pairs)) $null ($Wait + 30)
    }

    'raw' {
        if (-not $Arg1 -or -not $Arg2) { Write-Failure 'usage: raw <GET|POST> <bridge path> [-Body <json>]' 2 }
        Send-AndPrint $Arg1.ToUpperInvariant() (ConvertTo-UrlPath $Arg2) $Body (Get-TimeoutOr 100)
    }

    'test' {
        if (-not $Arg1) { Write-Failure 'usage: test <filter>   (for example: test RHAutomation.Live)' 2 }
        $testTimeout = Get-TimeoutOr 600

        $state = Get-RunningState $Name
        $temporary = $false
        if ($null -eq $state) {
            # One-shot: start a temporary client, run, stop.
            $Timeout = 0
            $state = Start-Instance $Name
            $temporary = $true
        }

        $response = Invoke-Bridge $state.port 'POST' '/test' (New-Body ([ordered]@{ filter = $Arg1; timeout = $testTimeout })) ($testTimeout + 30)

        if ($temporary) { [void](Stop-Instance $Name) }

        if (-not $response.Reached) { Write-Failure ('bridge request failed: ' + $response.Error) 1 @{ log = $state.log } }
        [Console]::Out.WriteLine($response.Text.Trim())
        if ($response.Status -ge 400 -or $response.Text -notmatch '"success":true') { exit 1 }
        exit 0
    }

    'logs' {
        $state = Read-State $Name
        $log = Join-Path $StateDir ($Name + '.log')
        if ($null -ne $state) { $log = $state.log }
        if (-not (Test-Path $log)) { Write-Failure ('no log file at ' + $log) 3 }

        if ($Pattern) {
            $lines = @(Select-String -Path $log -Pattern $Pattern | Select-Object -Last $Tail | ForEach-Object { $_.Line })
        } else {
            $lines = @(Get-Content -Path $log -Tail $Tail)
        }
        Write-Result ([ordered]@{ ok = $true; log = $log; count = $lines.Count; lines = $lines })
    }

    default {
        Write-Failure ("unknown command '" + $Command + "' (run: " + $ScriptName + " help)") 2
    }
}

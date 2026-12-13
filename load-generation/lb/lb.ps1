<#
Setup B load balancer: nginx for Windows on 127.0.0.1:18080, sharding by restaurant_name
(consistent hash) across the boards' static IPs 192.168.137.(100+N), port 80.

One-time setup: download the official nginx for Windows zip ("Stable version" on
nginx.org/en/download.html), unzip it, and rename the folder so that lb\nginx\nginx.exe exists.
Nothing is installed or registered; "stop" leaves no process behind.

Usage (normal PowerShell, no admin needed), from load-generation\lb:
    powershell -ExecutionPolicy Bypass -File .\lb.ps1 start  -Nodes 1,3,5
    powershell -ExecutionPolicy Bypass -File .\lb.ps1 status
    powershell -ExecutionPolicy Bypass -File .\lb.ps1 stop
#>
param(
    [Parameter(Mandatory = $true)][ValidateSet('start', 'stop', 'status')][string]$Action,
    [string]$Nodes = '1'  # a string: "-File" passes "1,3,5" as text, not an array
)

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$ngx = Join-Path $here 'nginx'
$exe = Join-Path $ngx 'nginx.exe'
$conf = Join-Path $ngx 'conf\nginx.conf'
if (-not (Test-Path $exe)) { Write-Host "nginx not found at $exe (see the top of lb.ps1)."; exit 1 }

function Get-Nginx { @(Get-Process nginx -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe }) }
function Invoke-Nginx([string[]]$NgxArgs) {
    Push-Location $ngx
    try { $out = & .\nginx.exe @NgxArgs 2>&1 | ForEach-Object { "$_" }; $code = $LASTEXITCODE }
    finally { Pop-Location }
    return @{ Code = $code; Out = ($out -join "`n") }
}
function Stop-Nginx {
    if ((Get-Nginx).Count -eq 0) { return }
    [void](Invoke-Nginx @('-s', 'quit'))
    for ($i = 0; $i -lt 20 -and (Get-Nginx).Count -gt 0; $i++) { Start-Sleep -Milliseconds 250 }
    Get-Nginx | Stop-Process -Force -ErrorAction SilentlyContinue
}

switch ($Action) {
    'start' {
        $list = @($Nodes -split '[,\s]+' | Where-Object { $_ } | ForEach-Object { [int]$_ })
        if ($list.Count -eq 0 -or @($list | Where-Object { $_ -lt 1 -or $_ -gt 99 }).Count -gt 0) {
            Write-Host 'Nodes must be numbers 1..99, e.g. -Nodes 1,3,5'; exit 1
        }
        $servers = ($list | ForEach-Object { "        server 192.168.137.$(100 + $_):80 max_fails=0;" }) -join "`n"
        $text = (Get-Content -Raw (Join-Path $here 'nginx.conf.template')).Replace('{{SERVERS}}', $servers).Replace('{{KEEPALIVE}}', "$(6 * $list.Count)")
        Stop-Nginx
        New-Item -ItemType Directory -Force (Join-Path $ngx 'logs'), (Join-Path $ngx 'temp') | Out-Null
        [IO.File]::WriteAllText($conf, $text.Replace("`r`n", "`n"), (New-Object Text.ASCIIEncoding))
        $test = Invoke-Nginx @('-t')
        if ($test.Code -ne 0) { Write-Host "nginx config test failed:`n$($test.Out)"; exit 1 }
        Start-Process -FilePath $exe -WorkingDirectory $ngx -WindowStyle Hidden
        Start-Sleep -Seconds 1
        $reply = curl.exe -s -m 3 http://127.0.0.1:18080/ping
        Write-Host "nginx started: 127.0.0.1:18080 -> boards $($list -join ', ')   /ping: $(if ($reply -eq 'ok') { 'ok' } else { 'NO REPLY' })"
    }
    'stop' {
        Stop-Nginx
        Write-Host "nginx stopped ($((Get-Nginx).Count) processes left)"
    }
    'status' {
        $p = Get-Nginx
        Write-Host "nginx processes: $($p.Count)"
        if (Test-Path $conf) { Select-String -Path $conf -Pattern '^\s+server 192' | ForEach-Object { Write-Host "  $($_.Line.Trim())" } }
        if ($p.Count -gt 0) {
            $reply = curl.exe -s -m 3 http://127.0.0.1:18080/ping
            Write-Host "  /ping via 127.0.0.1:18080: $(if ($reply -eq 'ok') { 'ok' } else { 'no reply' })"
        }
    }
}

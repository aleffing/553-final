<#
Lets WSL reach the ESPs. WSL (mirrored mode) shares 127.0.0.1 with Windows but
cannot see the hotspot subnet, so Windows forwards one local port per node:

    127.0.0.1:(18000+N)  ->  192.168.137.(100+N):80     (N = NODE_NUM in esp32/src/config.h)

Usage (add/remove need an Administrator PowerShell):
    powershell -ExecutionPolicy Bypass -File .\esp-forward.ps1 add    [-Nodes 1,2]   # default 1..5
    powershell -ExecutionPolicy Bypass -File .\esp-forward.ps1 remove [-Nodes 1,2]
    powershell -ExecutionPolicy Bypass -File .\esp-forward.ps1 status [-Nodes 1,2]

The rules persist across reboots (registry, via netsh). "remove" deletes only
these rules; it never runs "netsh interface portproxy reset".
#>
param(
    [Parameter(Mandatory = $true)][ValidateSet('add', 'remove', 'status')][string]$Action,
    [string]$Nodes = '1,2,3,4,5'  # a string: "-File" passes "1,2" as text, not an array
)

$NodeList = @($Nodes -split '[,\s]+' | Where-Object { $_ } | ForEach-Object { [int]$_ })
if (@($NodeList | Where-Object { $_ -lt 1 -or $_ -gt 99 }).Count -gt 0 -or $NodeList.Count -eq 0) { Write-Host "Nodes must be 1..99."; exit 1 }

$BasePort = 18000
$Listen = '127.0.0.1'
function Get-EspIp([int]$n) { "192.168.137.$(100 + $n)" }

if ($Action -ne 'status') {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $isAdmin = ([Security.Principal.WindowsPrincipal]$id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $isAdmin) { Write-Host "'$Action' needs an Administrator PowerShell."; exit 1 }
}

foreach ($n in $NodeList) {
    $port = $BasePort + $n
    $ip = Get-EspIp $n
    switch ($Action) {
        'add' {
            $out = netsh interface portproxy add v4tov4 listenaddress=$Listen listenport=$port connectaddress=$ip connectport=80
            if ($LASTEXITCODE -eq 0) { "node ${n}: added   ${Listen}:$port -> ${ip}:80" } else { "node ${n}: FAILED  $out" }
        }
        'remove' {
            $out = netsh interface portproxy delete v4tov4 listenaddress=$Listen listenport=$port
            if ($LASTEXITCODE -eq 0) { "node ${n}: removed ${Listen}:$port" } else { "node ${n}: no rule on ${Listen}:$port" }
        }
        'status' {
            $reply = curl.exe -s -m 2 "http://${Listen}:$port/ping"
            if ($reply -eq 'ok') { "node ${n}: ${Listen}:$port -> ${ip}:80  /ping ok" } else { "node ${n}: ${Listen}:$port -> ${ip}:80  no response" }
        }
    }
}

"`nCurrent portproxy rules:"
netsh interface portproxy show v4tov4

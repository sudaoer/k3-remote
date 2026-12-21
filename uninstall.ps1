param([string]$Board = 'k3')
$ErrorActionPreference = 'Stop'

Get-Content -Raw -LiteralPath "$PSScriptRoot/deploy.sh" | ssh $Board 'tr -d "\r" | sh -s -- uninstall'
if ($LASTEXITCODE) { throw '卸载 K3 Remote 失败' }
Write-Host '已卸载 K3 Remote。已加载的内核模块保留至重启，系统依赖包保留。'

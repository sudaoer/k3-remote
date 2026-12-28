param([string]$Board = 'k3', [switch]$LocalCursor)
$ErrorActionPreference = 'Stop'

$files = @(
    "$PSScriptRoot/server/output.py"
    "$PSScriptRoot/server/capture.py"
    "$PSScriptRoot/server/audio.py"
    "$PSScriptRoot/server/k3_cursor.py"
    "$PSScriptRoot/kernel/load-vkms.sh"
)
foreach ($name in 'k3-remote', 'k3-drm', 'k3-venc', 'k3-pointer.so', 'drm_shmem_helper.ko', 'vkms.ko') {
    $path = Join-Path $PSScriptRoot "out/$name"
    if (Test-Path -LiteralPath $path -PathType Leaf) { $files += $path }
}

$stage = ssh $Board 'mktemp -d .k3-remote.XXXXXXXXXX'
if ($LASTEXITCODE -or $stage -isnot [string] -or $stage -cnotmatch '^\.k3-remote\.[a-zA-Z0-9]{10}$') {
    throw '创建板端临时目录失败'
}
scp @files "${Board}:./$stage/"
if ($LASTEXITCODE) {
    ssh $Board "rm -f $stage/* && rmdir $stage"
    throw '上传板端文件失败'
}
$cursor = if ($LocalCursor) { 'local' } else { 'composited' }
Get-Content -Raw -LiteralPath "$PSScriptRoot/deploy.sh" | ssh $Board "tr -d '\r' | sh -s -- install $stage $cursor"
if ($LASTEXITCODE) { throw '部署 K3 Remote 失败' }
Write-Host '已部署 K3 Remote。用户桌面配置在下次登录时生效，首次安装或更新内核模块后请重启板子。'

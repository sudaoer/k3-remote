param([string]$Board = 'k3')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    & ./client/build.ps1
    if ($LASTEXITCODE) { throw '客户端编译失败' }
    docker build --output type=local,dest=out .
    if ($LASTEXITCODE) { throw '板端交叉编译失败' }
    ssh $Board 'mkdir -p ~/k3-remote'
    if ($LASTEXITCODE) { throw '创建部署目录失败' }
    scp out/k3-remote out/k3-drm out/k3-venc out/capture.py out/audio.py out/output.py "${Board}:./k3-remote/"
    if ($LASTEXITCODE) { throw '上传失败' }
    ssh $Board 'chmod +x ~/k3-remote/k3-remote ~/k3-remote/k3-drm ~/k3-remote/k3-venc'
    if ($LASTEXITCODE) { throw '设置执行权限失败' }
} finally {
    Pop-Location
}


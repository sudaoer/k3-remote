param([string]$Board = 'k3')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    & ./client/build.ps1
    if ($LASTEXITCODE) { throw '客户端编译失败' }
    docker build --output type=local,dest=out .
    if ($LASTEXITCODE) { throw '板端交叉编译失败' }
    ssh $Board 'mkdir -p ~/k3-remote && cd ~/k3-remote && test ! -L k3_cursor.py && { test ! -e k3_cursor.py || head -n 1 k3_cursor.py | tr -d "\r" | grep -Fxq "# K3-Remote"; }'
    if ($LASTEXITCODE) { throw '无法创建部署目录或 k3_cursor.py 已被占用。' }
    scp out/k3-remote out/k3-drm out/k3-venc out/k3-pointer.so out/capture.py out/audio.py out/output.py out/k3_cursor.py "${Board}:./k3-remote/"
    if ($LASTEXITCODE) { throw '上传失败' }
    ssh $Board 'chmod +x ~/k3-remote/k3-remote ~/k3-remote/k3-drm ~/k3-remote/k3-venc'
    if ($LASTEXITCODE) { throw '设置执行权限失败' }
} finally {
    Pop-Location
}


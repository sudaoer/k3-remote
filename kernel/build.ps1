param([string]$Board = 'k3')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $commit = '010bb57f2d13304633364d4e99418d64ac502743'
    $pool = 'https://archive.spacemit.com/bianbu4/pool/main/l/linux-riscv-spacemit-generic/'
    New-Item -ItemType Directory -Force cache | Out-Null
    function Get-KernelArchive([string]$Url, [string]$Path) {
        if (!(Test-Path -LiteralPath $Path)) {
            curl.exe -fSL --retry 3 $Url -o "$Path.part"
            if ($LASTEXITCODE) { throw "下载失败 $Url" }
            Move-Item -LiteralPath "$Path.part" -Destination $Path
        }
    }
    Get-KernelArchive "https://codeload.github.com/spacemit-com/linux-6.18/tar.gz/$commit" cache/linux.tar.gz
    Get-KernelArchive "${pool}linux-headers-6.18.3-generic_6.18.3-1.0.11.4_riscv64.deb" cache/headers.deb
    scp "${Board}:/boot/config-6.18.3-generic" cache/config
    if ($LASTEXITCODE) { throw '读取板端内核配置失败' }
    docker build --output type=local,dest=../out .
    if ($LASTEXITCODE) { throw 'VKMS 模块编译失败' }
    ssh $Board 'mkdir -p ~/k3-remote'
    if ($LASTEXITCODE) { throw '创建模块目录失败' }
    scp ../out/drm_shmem_helper.ko ../out/vkms.ko load-vkms.sh "${Board}:./k3-remote/"
    if ($LASTEXITCODE) { throw '上传模块失败' }
} finally {
    Pop-Location
}

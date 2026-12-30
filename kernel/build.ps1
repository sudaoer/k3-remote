param([string]$Board = 'k3')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $kernel = ssh $Board 'uname -rv'
    if ($LASTEXITCODE) { throw '读取板端内核版本失败' }
    switch -Wildcard ($kernel) {
        '6.18.3-generic #1.0.11.4 *' {
            $version = '6.18.3-1.0.11.4'
            $commit = '010bb57f2d13304633364d4e99418d64ac502743'
            $sourceHash = 'b207350668ab96c20ed47810cc4857efe4424a139ee7fc645c39f834f443bc81'
            $headersHash = 'f7610a7c54b874ebbb15ee1413d2ad4f32bbc144e4580a470a2725d0b13a376c'
            $configHash = '079eb54e7be2cf073c8ba11d29826b3e8ea6e743281bec1ec95bba6f2cbe1b9e'
            $symversHash = 'c71510784151ed390426e484b29d2226ae0a656c189eeb4a40c1e7dd1d37155b'
        }
        '6.18.58-generic #1.1.1.4 *' {
            $version = '6.18.58-1.1.1.4'
            $commit = 'e89d8d68c2bbc68c79f2f8fb15167ae10c429239'
            $sourceHash = '740565de7bf6b6ad843e572cae23850a631aa997bc4d0088378c111d80fbf98f'
            $headersHash = '3aee64c392324e069cd7888f3ff7ff3f74f023b0292297f7418b2353dbe79994'
            $configHash = '9502788f5f8386d2a967a89fa39f3f5271c5795e1ded901372c553a0cbeba07b'
            $symversHash = 'b1ead274865371a235208a505b134a87c723bc5c7dfcc4cdfc1e9d7d44664eb5'
        }
        default { throw "未支持的板端内核 $kernel" }
    }
    $release = $kernel.Split(' ')[0]
    $cache = "cache/$version"
    $pool = 'https://archive.spacemit.com/bianbu4/pool/main/l/linux-riscv-spacemit-generic/'
    New-Item -ItemType Directory -Force $cache | Out-Null
    function Get-KernelArchive([string]$Url, [string]$Path) {
        if (!(Test-Path -LiteralPath $Path)) {
            curl.exe -fSL --retry 3 $Url -o "$Path.part"
            if ($LASTEXITCODE) { throw "下载失败 $Url" }
            Move-Item -LiteralPath "$Path.part" -Destination $Path
        }
    }
    Get-KernelArchive "https://codeload.github.com/spacemit-com/linux-6.18/tar.gz/$commit" "$cache/linux.tar.gz"
    Get-KernelArchive "${pool}linux-headers-${release}_${version}_riscv64.deb" "$cache/headers.deb"
    scp "${Board}:/boot/config-$release" "$cache/config"
    if ($LASTEXITCODE) { throw '读取板端内核配置失败' }
    docker build --output type=local,dest=../out --build-arg VERSION=$version `
        --build-arg SOURCE_SHA256=$sourceHash --build-arg HEADERS_SHA256=$headersHash `
        --build-arg CONFIG_SHA256=$configHash --build-arg SYMVERS_SHA256=$symversHash .
    if ($LASTEXITCODE) { throw 'VKMS 模块编译失败' }
    ssh $Board 'mkdir -p ~/k3-remote'
    if ($LASTEXITCODE) { throw '创建模块目录失败' }
    scp ../out/drm_shmem_helper.ko ../out/vkms.ko load-vkms.sh "${Board}:./k3-remote/"
    if ($LASTEXITCODE) { throw '上传模块失败' }
} finally {
    Pop-Location
}

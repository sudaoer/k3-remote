$ErrorActionPreference = 'Stop'
$out = Join-Path $PSScriptRoot '../out'
$name = 'ffmpeg-9.1-full_build-shared'
$ffmpeg = Join-Path $out $name
$archive = "$ffmpeg.7z"
$sha256 = '6BC6F09CD4379ED914489728044C1E0115861A9D47F7A1C07D71B8BEC02708D7'
if (!(Test-Path "$ffmpeg/include/libavcodec/avcodec.h")) {
    New-Item -ItemType Directory -Force $out | Out-Null
    if (!(Test-Path $archive) -or (Get-FileHash $archive).Hash -ne $sha256) {
        Invoke-WebRequest "https://www.gyan.dev/ffmpeg/builds/packages/$name.7z" -OutFile $archive
    }
    if ((Get-FileHash $archive).Hash -ne $sha256) { throw 'FFmpeg 开发包校验失败' }
    tar.exe -xf $archive -C $out "$name/include" "$name/lib" "$name/bin"
    if ($LASTEXITCODE) { throw 'FFmpeg 开发包解压失败' }
}
clang++ -std=c++20 -Wall -Wextra -O2 -static -municode -mwindows "$PSScriptRoot/main.cpp" `
    "-I$ffmpeg/include" "-L$ffmpeg/lib" -lavcodec -lavutil -lswscale `
    -lws2_32 -lgdi32 -luser32 -lole32 -ldwmapi -luxtheme -ladvapi32 -o "$PSScriptRoot/K3Remote.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
foreach ($dll in 'avcodec-63', 'avutil-61', 'swresample-7', 'swscale-10') {
    Copy-Item "$ffmpeg/bin/$dll.dll" $PSScriptRoot -Force
}

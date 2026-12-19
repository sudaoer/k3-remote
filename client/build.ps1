$ErrorActionPreference = 'Stop'
clang++ -std=c++20 -Wall -Wextra -O2 -static -municode "$PSScriptRoot/main.cpp" -lws2_32 -lgdi32 -luser32 -o "$PSScriptRoot/K3Remote.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }

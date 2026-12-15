# 构建 SmartP 决策引擎（复用玻璃窗 MIT 决策核心）。
# 用法: powershell -File addons/SmartP/native/build_engine.ps1
param(
    [string]$Out = ""
)
$ErrorActionPreference = 'Stop'

$Here = Split-Path $PSScriptRoot -Parent
$Native = $PSScriptRoot
$Vendor = Join-Path $Native 'vendor'

$cxx = 'D:\env\mingw64\bin\x86_64-w64-mingw32-g++.exe'
if (-not (Test-Path $cxx)) { throw "g++ not found: $cxx" }

if (-not $Out) { $Out = Join-Path $Native 'SmartPEngine.exe' }

$srcs = @(
    (Join-Path $Native 'engine_main.cpp'),
    (Join-Path $Vendor 'src\rules\builtin_rules.cpp'),
    (Join-Path $Vendor 'src\rules\predicates.cpp'),
    (Join-Path $Vendor 'src\rules\evaluator.cpp'),
    (Join-Path $Vendor 'src\engine\decider.cpp'),
    (Join-Path $Vendor 'src\engine\clash_dp.cpp'),
    (Join-Path $Vendor 'src\engine\global_repair.cpp'),
    (Join-Path $Vendor 'src\engine\tactical_planner.cpp')
)

$flags = @(
    '-std=c++17', '-O2', '-fms-extensions',
    '-I' + (Join-Path $Vendor 'include'),
    '-I' + (Join-Path $Vendor 'bridge'),
    '-I' + (Join-Path $Vendor 'src\engine')
)

& $cxx @flags @srcs -o $Out -static-libgcc -static-libstdc++ -s
if ($LASTEXITCODE -ne 0) { throw 'SmartPEngine build failed' }
Write-Output ("OK -> {0} ({1} bytes)" -f $Out, (Get-Item $Out).Length)

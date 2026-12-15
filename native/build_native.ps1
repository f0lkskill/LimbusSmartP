# 构建 SmartP 原生 DLL（x64 MinGW）
# 用法: powershell -File addons/SmartP/native/build_native.ps1 [-O2]
# 产物: addons/SmartP/smartp.dll
param(
    [switch]$O2,
    [string]$Out = ""
)
$ErrorActionPreference = 'Stop'

$Native = $PSScriptRoot
$Addon = Split-Path $Native -Parent
$Project = Split-Path (Split-Path $Addon -Parent) -Parent
$WarpHook = Join-Path (Split-Path $Addon -Parent) 'WarpHook'
$Mh = Join-Path $Native 'third_party\minhook'
$Vendor = Join-Path $Native 'vendor'
$VendorIncs = @(
    "-I$(Join-Path $Vendor 'include')",
    "-I$(Join-Path $Vendor 'bridge')",
    "-I$(Join-Path $Vendor 'src\engine')"
)
$Build = Join-Path $env:TEMP 'smartp_native_build'
New-Item -ItemType Directory -Force -Path $Build | Out-Null

$cc = 'D:\env\mingw64\bin\x86_64-w64-mingw32-gcc.exe'
$cxx = 'D:\env\mingw64\bin\x86_64-w64-mingw32-g++.exe'
$opt = if ($O2) { @('-O2', '-DNDEBUG') } else { @('-O1', '-DNDEBUG') }

$incs = @(
    "-I$Native",
    "-I$(Join-Path $Native 'generated')",
    "-I$(Join-Path $Vendor 'include')",
    "-I$(Join-Path $Vendor 'bridge')",
    "-I$(Join-Path $Mh 'include')",
    "-I$(Join-Path $Mh 'src\hde')",
    "-I$(Join-Path $Native 'third_party\warphook\include')"
)

function Compile-C([string]$file) {
    $obj = Join-Path $Build ((Split-Path $file -Leaf) + '.o')
    & $cc -c $opt -Wall $incs $file -o $obj
    if ($LASTEXITCODE -ne 0) { throw "gcc failed: $file" }
    return $obj
}

function Compile-Cpp([string]$file) {
    $obj = Join-Path $Build ((Split-Path $file -Leaf) + '.o')
    & $cxx -c $opt -Wall -std=c++17 $incs $file -o $obj
    if ($LASTEXITCODE -ne 0) { throw "g++ failed: $file" }
    return $obj
}

# vendor 决策引擎（与 SmartPEngine.exe 相同源码）编译进 DLL，避免每回合
# 启动外部进程把游戏主线程卡住。
function Compile-Vendor([string]$file) {
    $obj = Join-Path $Build ('vendor_' + (Split-Path $file -Leaf) + '.o')
    & $cxx -c $opt -Wall -std=c++17 -fms-extensions $incs $VendorIncs $file -o $obj
    if ($LASTEXITCODE -ne 0) { throw "g++ failed: $file" }
    return $obj
}

# buff 枚举表从 Python 生成，避免两份映射漂移。发布构建只需要现成的 .inc；
# buff_keywords.py 更新后手动跑 tools/dev/gen_smartp_buff_table.py 重新生成。
$BuffInc = "$Native\generated\buff_keywords.inc"
if (-not (Test-Path $BuffInc)) {
    $GenScript = "$Project\tools\dev\gen_smartp_buff_table.py"
    Write-Output "python gen: $GenScript"
    & python $GenScript
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $BuffInc)) {
        throw 'generate buff_keywords.inc failed'
    }
}

$objs = @()
foreach ($name in 'smartp_main.cpp', 'smartp_snapshot.cpp', 'smartp_wire.cpp',
                   'smartp_engine.cpp', 'smartp_writeback.cpp',
                   'smartp_overlay.cpp') {
    $objs += Compile-Cpp (Join-Path $Native $name)
}
$objs += Compile-Vendor (Join-Path $Native 'smartp_engine_inproc.cpp')
foreach ($name in 'builtin_rules.cpp', 'predicates.cpp', 'evaluator.cpp') {
    $objs += Compile-Vendor (Join-Path $Vendor "src\rules\$name")
}
foreach ($name in 'decider.cpp', 'clash_dp.cpp', 'global_repair.cpp',
                   'tactical_planner.cpp') {
    $objs += Compile-Vendor (Join-Path $Vendor "src\engine\$name")
}
foreach ($name in 'hook.c', 'buffer.c', 'trampoline.c') {
    $objs += Compile-C (Join-Path $Mh "src\$name")
}
$objs += Compile-C (Join-Path $Mh 'src\hde\hde64.c')

$OutArg = $Out
$DefaultOut = Join-Path $Addon 'smartp.dll'
$Out = if ($OutArg) { $OutArg } else { $DefaultOut }
if (-not $OutArg -and (Test-Path $DefaultOut)) {
    # 游戏正在运行时正式 DLL 会被映射、无法覆盖；自动改产 smartp.new.dll。
    try {
        $probe = [System.IO.File]::Open($DefaultOut, 'Open', 'Write', 'ReadWrite')
        $probe.Close()
    } catch {
        $Out = Join-Path $Addon 'smartp.new.dll'
    }
}
& $cxx -shared -o $Out @objs -luser32 -lgdi32 -static-libgcc -static-libstdc++ -s
if ($LASTEXITCODE -ne 0 -and -not $OutArg -and $Out -eq $DefaultOut) {
    $Out = Join-Path $Addon 'smartp.new.dll'
    & $cxx -shared -o $Out @objs -luser32 -lgdi32 -static-libgcc -static-libstdc++ -s
}
if ($LASTEXITCODE -ne 0) { throw 'link failed' }
Write-Output "OK -> $Out ($((Get-Item $Out).Length) bytes)"

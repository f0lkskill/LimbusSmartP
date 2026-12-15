$ErrorActionPreference='Stop'
$CloseOnly=($args -contains '-Close')
$ServerPid=0
$Url=''
if($CloseOnly){
  $dataRoot=[string]$args[1]
}else{
  $ServerPid=[int]$args[0]
  $Url=[string]$args[1]
  $dataRoot=[string]$args[2]
}
New-Item -ItemType Directory -Force -Path $dataRoot | Out-Null
$addon=Split-Path $PSScriptRoot -Parent
$launcherRoot=Split-Path (Split-Path $addon -Parent) -Parent
$lock=Join-Path $dataRoot 'smartp-webview-window.json'
function Stop-OldWindow {
  try{
    if(Test-Path -LiteralPath $lock){
      $info=Get-Content -LiteralPath $lock -Raw -Encoding UTF8|ConvertFrom-Json
      if($info.pid){ Stop-Process -Id ([int]$info.pid) -Force -ErrorAction SilentlyContinue }
      Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue
    }
  }catch{}
  try{
    Get-CimInstance Win32_Process|Where-Object{
      $_.CommandLine -and $_.CommandLine -like '*launch_webview.py*SmartP*'
    }|ForEach-Object{ Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
  }catch{}
}
Stop-OldWindow
if($CloseOnly){ exit 0 }
$pyCandidates=@(
  (Join-Path $launcherRoot 'venv\Scripts\python.exe'),
  (Join-Path $launcherRoot 'resources\mod_loader\_internal\venv\Bins\python.exe')
)
$py=$null
foreach($c in $pyCandidates){
  if(Test-Path -LiteralPath $c){
    & $c -c "import webview" 2>$null | Out-Null
    if($LASTEXITCODE -eq 0){ $py=$c; break }
  }
}
if(-not $py){ exit 1 }
$script=Join-Path $PSScriptRoot 'launch_webview.py'
if(-not (Test-Path -LiteralPath $script)){ exit 1 }
try {
  Start-Process -FilePath $py -ArgumentList @(
    ('"'+$script+'"'),
    '--url', ('"'+$Url+'"'),
    '--server-pid', "$ServerPid",
    '--data-root', ('"'+$dataRoot+'"'),
    '--log-dir', ('"'+$dataRoot+'"')
  ) -WindowStyle Hidden
} catch {
  exit 1
}

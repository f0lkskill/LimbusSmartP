param([int]$OwnerId,[string]$Url,[string]$LauncherRoot,[string]$Session,[string]$Profile)
$ErrorActionPreference = 'Stop'
$owner = $null
$form = $null
$timer = $null
$script:windowError = ''
function Fail-Window($errorRecord){
    $script:windowError = $errorRecord.ToString()
    if($form){$form.Close()}
}
try {
    $local = [Uri]$Url
    if($local.Scheme -ne 'http' -or $local.Host -ne '127.0.0.1'){throw 'Invalid local panel URL'}
    $owner = Get-Process -Id $OwnerId
    $null = $owner.Handle
    if($owner.HasExited){exit 0}
    Add-Type -AssemblyName System.Windows.Forms
    Add-Type -AssemblyName System.Drawing
    $lib = Join-Path $LauncherRoot '_internal\webview\lib'
    Add-Type -Path (Join-Path $lib 'Microsoft.Web.WebView2.Core.dll')
    Add-Type -Path (Join-Path $lib 'Microsoft.Web.WebView2.WinForms.dll')
    $env:PATH = (Join-Path $lib 'runtimes\win-x64\native') + ';' + $env:PATH
    New-Item -Path $Profile -ItemType Directory -Force | Out-Null
    $form = New-Object Windows.Forms.Form
    $form.Text = '智能P键 设置'
    $form.ClientSize = New-Object Drawing.Size(920,720)
    $form.StartPosition = 'CenterScreen'
    $web = New-Object Microsoft.Web.WebView2.WinForms.WebView2
    $web.Dock = 'Fill'
    $form.Controls.Add($web)
    $web.add_CoreWebView2InitializationCompleted({param($sender,$event)
        try {
            if(!$event.IsSuccess){throw $event.InitializationException}
            $web.CoreWebView2.add_NewWindowRequested({param($sender,$event) $event.Handled=$true})
            $web.CoreWebView2.add_NavigationCompleted({param($sender,$event)
                try {
                    if(!$event.IsSuccess){throw ('WebView2 navigation: '+$event.WebErrorStatus)}
                    if($form.Visible){[IO.File]::WriteAllText((Join-Path $Session 'ready'),"$PID")}
                } catch {Fail-Window $_}
            })
            $web.CoreWebView2.Navigate($Url)
        } catch {Fail-Window $_}
    })
    $form.add_Shown({
        try {
            $environment = [Microsoft.Web.WebView2.Core.CoreWebView2Environment]::CreateAsync($null,$Profile,$null).GetAwaiter().GetResult()
            $null = $web.EnsureCoreWebView2Async($environment)
        } catch {Fail-Window $_}
    })
    $timer = New-Object Windows.Forms.Timer
    $timer.Interval = 200
    $timer.add_Tick({
        if($owner.HasExited -or [IO.File]::Exists((Join-Path $Session 'close'))){$form.Close();return}
        $focus = Join-Path $Session 'focus'
        if([IO.File]::Exists($focus)){
            [IO.File]::Delete($focus)
            if($form.WindowState -eq 'Minimized'){$form.WindowState='Normal'}
            $form.Activate()
        }
    })
    $timer.Start()
    [Windows.Forms.Application]::Run($form)
    if($script:windowError){exit 1}
} catch {
    Fail-Window $_
    exit 1
} finally {
    if($timer){$timer.Dispose()}
    if($form){$form.Dispose()}
}

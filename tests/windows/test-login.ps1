# Windows PowerShell 5.1. Use a fresh extraction and a dedicated QA account.
param([Parameter(Mandatory)][string]$Directory)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
$root=(Resolve-Path -LiteralPath $Directory).Path
$app=(Resolve-Path -LiteralPath (Join-Path $root App/bin/RemoteX.exe)).Path
if(Get-ChildItem -LiteralPath (Join-Path $root Data) -Force -ErrorAction SilentlyContinue){throw 'Use a clean extraction.'}
if(Get-Process RemoteX -ErrorAction SilentlyContinue | Where-Object Path -eq $app){throw 'Client already running.'}
$user=[Console]::ReadLine()
$secret=[Console]::ReadLine()
if(!$user -or !$secret){throw 'Pass QA username and password on stdin, one line each.'}
function Get-Elements {
 $window=[System.Windows.Automation.AutomationElement]::FromHandle($client.MainWindowHandle)
 $window.FindAll([System.Windows.Automation.TreeScope]::Descendants,[System.Windows.Automation.Condition]::TrueCondition)
}
function Wait-ForLabel([string]$pattern){
 $limit=[DateTime]::UtcNow.AddSeconds(18)
 do{
  Start-Sleep -Milliseconds 180
  foreach($item in Get-Elements){
   if(!$item.Current.IsOffscreen -and $item.Current.Name -match $pattern){ return }
  }
 }while([DateTime]::UtcNow -lt $limit)
 throw "Missing UI state: $pattern"
}
function Invoke-Button([string]$label){
 $button=Get-Elements | Where-Object {$_.Current.ControlType.ProgrammaticName -eq 'ControlType.Button' -and $_.Current.Name -eq $label -and !$_.Current.IsOffscreen} | Select-Object -First 1
 $button.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
}
function Set-Field($field,[string]$value){
 $field.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).SetValue($value)
}
Start-Process -FilePath (Join-Path $root RemoteX.exe) -WorkingDirectory $root -WindowStyle Hidden
$limit=[DateTime]::UtcNow.AddSeconds(12)
do {
 Start-Sleep -Milliseconds 200
 $client=Get-Process RemoteX | Where-Object {$_.Path -eq $app -and $_.MainWindowHandle -ne [IntPtr]::Zero}
}while(!$client -and [DateTime]::UtcNow -lt $limit)
if(!$client){throw 'Missing client window.'}
try{
 Wait-ForLabel '^登录$'
 $fields=@(Get-Elements | Where-Object {$_.Current.ControlType.ProgrammaticName -eq 'ControlType.Edit' -and !$_.Current.IsOffscreen})
 if($fields.Count -ne 3 -or !$fields[2].Current.IsPassword){throw 'Unexpected form'}
 $origin=$fields[0].GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value
 if($origin -cne 'https://remotex.astrogate.online'){throw 'Unexpected endpoint'}
 Invoke-Button '登录'
 Wait-ForLabel '^请输入账号或邮箱'
 Set-Field $fields[1] $user
 Invoke-Button '登录'
 Wait-ForLabel '^请输入密码'
 Write-Output 'Empty account and password validated.'
 Set-Field $fields[1] ('rx-'+[guid]::NewGuid().ToString('N')+'@example.test')
 Set-Field $fields[2] ([guid]::NewGuid().ToString('N'))
 Invoke-Button '登录'
 Wait-ForLabel '^账号或密码错误'
 Write-Output 'HTTP 401 feedback visible.'
 Set-Field $fields[1] $user
 Set-Field $fields[2] $secret
 Invoke-Button '登录'
 Wait-ForLabel '^退出登录$'
 Wait-ForLabel '（本机）'
 Wait-ForLabel '^在线$'
 Wait-ForLabel '^0\.3\.1$'
 Write-Output 'Login, automatic enrollment and online device list verified.'
 Start-Sleep -Milliseconds 800
 Invoke-Button '退出登录'
 Wait-ForLabel '^已退出登录$'
 Write-Output 'Sign out verified.'
}finally{
 if(!$client.HasExited){[void]$client.CloseMainWindow()}
}

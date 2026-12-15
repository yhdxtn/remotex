param(
    [Parameter(Mandatory)][string]$Package,
    [Parameter(Mandatory)][string]$WorkingDirectory
)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
$check=Join-Path $WorkingDirectory ('解压 验证-' + [guid]::NewGuid().ToString('N').Substring(0,8))
[IO.Compression.ZipFile]::ExtractToDirectory((Resolve-Path -LiteralPath $Package).Path,$check)
$root=Join-Path $check RemoteX-Portable
$bin=Join-Path $root App/bin
foreach ($name in @('RemoteX.exe','rxlink.exe','sunshine/sunshine.exe','sunshine/assets/apps.json',
    'Qt6Widgets.dll','SDL2.dll','SDL3.dll','avcodec-63.dll','opus.dll','msvcp140.dll',
    'msvcp140_1.dll','msvcp140_2.dll','vcruntime140.dll','vcruntime140_1.dll')) {
    if (!(Test-Path -LiteralPath (Join-Path $bin $name) -PathType Leaf)) {throw "Missing $name"}
}
if (Test-Path -LiteralPath (Join-Path $root Data)) { throw 'The package contains user data.' }
$forbidden=Get-ChildItem -LiteralPath $root -Force -File -Recurse | Where-Object {
  $_.Name -match '^(Probe\.exe|probe\.json|sunshinesvc\.exe|\.env|.*\.(ini|log|key|pfx|pem|bat|ps1))$'
}
if ($forbidden) {throw "Unexpected files: $($forbidden.Name)"}
$oldPath=$env:Path
try {
    $env:Path="$env:SystemRoot\System32;$env:SystemRoot"
    $p=Start-Process -FilePath (Join-Path $root RemoteX.exe) -ArgumentList '--self-test' -WorkingDirectory $check -WindowStyle Hidden -PassThru -Wait
    if($p.ExitCode -ne 0){ throw "Portable self-test failed ($($p.ExitCode))" }
} finally { $env:Path=$oldPath }
Write-Output "Portable extraction, launcher, Qt TLS, DPAPI and protocol ownership checks passed: $root"

param(
    [Parameter(Mandatory)][string]$Package,
    [Parameter(Mandatory)][string]$WorkingDirectory
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$msi = (Resolve-Path -LiteralPath $Package).Path
$root = (New-Item -ItemType Directory -Path $WorkingDirectory -Force).FullName
$target = Join-Path $root ("image-" + [guid]::NewGuid().ToString("N"))
$arguments = '/a "' + $msi + '" /qn /norestart TARGETDIR="' + $target + '"'
$process = Start-Process msiexec.exe -ArgumentList $arguments -Wait -WindowStyle Hidden -PassThru
if ($process.ExitCode -ne 0) { throw "Administrative installation failed ($($process.ExitCode))." }
$application = Get-ChildItem -LiteralPath $target -Recurse -File -Filter RemoteX.exe | Select-Object -First 1
if (!$application) { throw 'RemoteX.exe is missing from the MSI image.' }
foreach ($file in @('rxlink.exe','sunshine/sunshine.exe','sunshine/assets/desktop.png','avcodec-63.dll','SDL2.dll','SDL3.dll','opus.dll')) {
    if (!(Test-Path -LiteralPath (Join-Path $application.DirectoryName $file))) {throw "Missing $file"}
}
$probe = Start-Process $application.FullName -ArgumentList '--self-test' -Wait -WindowStyle Hidden -PassThru
if ($probe.ExitCode -ne 0) { throw "Installed image self-test failed ($($probe.ExitCode))." }
Write-Output 'MSI extraction, DPAPI and Qt TLS passed.'


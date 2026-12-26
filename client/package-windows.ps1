param(
    [Parameter(Mandatory)][string]$QtPrefix,
    [Parameter(Mandatory)][string]$WorkingDirectory,
    [Parameter(Mandatory)][string]$OutputFile,
    [string]$Wix = 'wix',
    [string]$Ninja = 'ninja',
    [string]$NativeArchive,
    [string]$SunshineArchive,
    [switch]$Portable,
    [string]$CrtDirectory
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (-not $env:VCINSTALLDIR) { throw 'Run this in the Visual Studio x64 Developer PowerShell.' }

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed ($LASTEXITCODE)." }
}

$root = Split-Path $PSScriptRoot
$qt = (Resolve-Path -LiteralPath $QtPrefix).Path
$workspace = (New-Item -ItemType Directory -Path $WorkingDirectory -Force).FullName
function Expand-Verified([string]$Label,[string]$Path,[string]$Url,[string]$Sha) {
    if (!$Path) {
        $Path = Join-Path $workspace "$Label.zip"
        if (!(Test-Path -LiteralPath $Path)) { Invoke-WebRequest -Uri $Url -OutFile $Path }
    }
    if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $Sha) { throw "$Label checksum mismatch" }
    $dir = Join-Path $workspace ("$Label-" + [guid]::NewGuid().ToString('N').Substring(0,8))
    Expand-Archive -LiteralPath $Path -DestinationPath $dir
    return $dir
}
$native = Expand-Verified native $NativeArchive 'https://github.com/moonlight-stream/moonlight-qt-deps/releases/download/v23/windows-x64.zip' 'ABADD31151B56B9E3C41744BB9257010B74858FE4AEB046AACFFB795151581E3'
$engine = Expand-Verified host $SunshineArchive 'https://github.com/SunshineStream/Sunshine/releases/download/v2026.914.233613/Sunshine-Windows-AMD64-lite.zip' '233008e46f4c0e501a586cbfd6c4fd4a4c0d414a0b5fc7f13c070eb92ec3824b'
$engine = (Get-ChildItem -LiteralPath $engine -Recurse -File -Filter sunshine.exe | Select-Object -First 1).DirectoryName
$native = (Get-ChildItem -LiteralPath $native -Recurse -File -Filter libcrypto.lib | Select-Object -First 1).Directory.Parent.Parent.FullName
$build = Join-Path $workspace $(if ($Portable) { 'portable-build' } else { 'build' })
$portableMode = if ($Portable) { 'ON' } else { 'OFF' }
$stage = Join-Path $workspace ("stage-" + [guid]::NewGuid().ToString("N"))
$ninjaPath = (Get-Command $Ninja -CommandType Application -ErrorAction Stop).Source
Invoke-Checked cmake @('-S', $PSScriptRoot, '-B', $build, '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$ninjaPath",
    "-DCMAKE_PREFIX_PATH=$qt", "-DNATIVE=$native", "-DRX_PORTABLE=$portableMode", '-DRX_WINDOWS_PROBE=OFF', '-DCMAKE_BUILD_TYPE=Release')
# Localized MSVC include output can leave Ninja's header dependencies incomplete.
Invoke-Checked cmake @('--build', $build,'--clean-first','--parallel','6')
Invoke-Checked cmake @('--install', $build, '--prefix', $stage)
if ($Portable) {
    if ([IO.Path]::GetExtension($OutputFile) -ne '.zip') { throw 'Portable output must end in .zip' }
    if (!$CrtDirectory) { $CrtDirectory = Join-Path $env:VCToolsRedistDir 'x64/Microsoft.VC143.CRT' }
    foreach ($name in @('msvcp140.dll','msvcp140_1.dll','msvcp140_2.dll','vcruntime140.dll','vcruntime140_1.dll')) {
        Copy-Item -LiteralPath (Join-Path $CrtDirectory $name) -Destination (Join-Path $stage bin)
    }
    $hostDir = New-Item -ItemType Directory -Path (Join-Path $stage bin/sunshine)
    foreach ($name in @('sunshine.exe','zlib1.dll','assets')) {
        Copy-Item -LiteralPath (Join-Path $engine $name) -Destination $hostDir.FullName -Recurse
    }
} else {
    Copy-Item -LiteralPath $engine -Destination (Join-Path $stage bin/sunshine) -Recurse
}
Push-Location (Join-Path $root server)
try {
    Invoke-Checked go @('build','-trimpath','-ldflags','-s -w','-o',(Join-Path $stage bin/rxlink.exe),'./cmd/rxlink')
} finally { Pop-Location }
$launcher = Join-Path $stage 'bin/RemoteX.exe'
$test = Start-Process -FilePath $launcher -ArgumentList '--self-test' -WorkingDirectory $stage -Wait -WindowStyle Hidden -PassThru
if ($test.ExitCode -ne 0) { throw "Qt deployment self-test failed ($($test.ExitCode))." }

Copy-Item (Join-Path $root LICENSE) (Join-Path $stage LICENSE.txt)
Copy-Item (Join-Path $root docs/licensing.md) $stage
Copy-Item (Join-Path $root third_party/licenses) (Join-Path $stage Licenses) -Recurse
Copy-Item (Join-Path $root third_party/dependencies/go) (Join-Path $stage Licenses/go) -Recurse
Copy-Item (Join-Path $root third_party/dependencies/go.json) (Join-Path $stage Licenses)

if ($Portable) {
    $bundle = Join-Path $workspace ("zip-" + [guid]::NewGuid().ToString('N').Substring(0,8))
    $portableRoot = Join-Path $bundle 'RemoteX-Portable'
    $app = (New-Item -ItemType Directory -Path (Join-Path $portableRoot App) -Force).FullName
    Copy-Item -LiteralPath (Join-Path $stage PortableLauncher.exe) -Destination (Join-Path $portableRoot RemoteX.exe)
    foreach ($item in @('bin','plugins','Licenses','LICENSE.txt','licensing.md')) {
        Copy-Item -LiteralPath (Join-Path $stage $item) -Destination $app -Recurse
    }
    Copy-Item -LiteralPath (Join-Path $root docs/portable.md) -Destination (Join-Path $portableRoot '使用说明.txt')
    $out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFile)
    [IO.Compression.ZipFile]::CreateFromDirectory($bundle,$out)
    & (Join-Path $PSScriptRoot test-portable.ps1) -Package $out -WorkingDirectory $workspace
    return
}

$settings = [System.Xml.XmlWriterSettings]::new()
$settings.Indent = $true
$source = Join-Path $workspace 'RemoteX.wxs'
$namespace = 'http://wixtoolset.org/schemas/v4/wxs'
$xml = [System.Xml.XmlWriter]::Create($source, $settings)
$componentIds = [System.Collections.Generic.List[string]]::new()

function Write-Contents([System.IO.DirectoryInfo]$Folder) {
    foreach ($item in Get-ChildItem -LiteralPath $Folder.FullName -File | Sort-Object Name) {
        $relative = [System.IO.Path]::GetRelativePath($stage, $item.FullName).Replace('\','/')
        $hash = [Convert]::ToHexString([System.Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($relative))).Substring(0,30)
        $xml.WriteStartElement('Component')
        $xml.WriteAttributeString('Id', "C_$hash")
        $componentIds.Add("C_$hash")
        $guid = [guid]::new($hash.Insert(0, "fe").ToLowerInvariant())
        $xml.WriteAttributeString('Guid', $guid.ToString())
        $xml.WriteStartElement('File')
        $xml.WriteAttributeString('Id', "F_$hash")
        $xml.WriteAttributeString('Source', $item.FullName)
        if ($relative -eq 'bin/RemoteX.exe') {
            $xml.WriteStartElement('Shortcut')
            $xml.WriteAttributeString('Id', 'LaunchRemoteX')
            $xml.WriteAttributeString('Name', 'RemoteX')
            $xml.WriteAttributeString('Directory', 'ProgramMenuFolder')
            $xml.WriteEndElement()
        }
        $xml.WriteEndElement()
        if ($relative -eq 'bin/RemoteX.exe') {
            foreach ($reg in @(
                @{Key='Software\Classes\remotex'; Value='URL:RemoteX Desktop'},
                @{Key='Software\Classes\remotex'; Name='URL Protocol'; Value=''},
                @{Key='Software\Classes\remotex\shell\open\command'; Value=('"[#F_' + $hash + ']" "%1"')}
            )) {
                $xml.WriteStartElement('RegistryValue')
                $xml.WriteAttributeString('Root','HKCU')
                $xml.WriteAttributeString('Type','string')
                foreach ($attr in $reg.Keys) { $xml.WriteAttributeString($attr, $reg[$attr]) }
                $xml.WriteEndElement()
            }
        }
        $xml.WriteStartElement('RegistryValue')
        $xml.WriteAttributeString('Root', 'HKCU')
        $xml.WriteAttributeString('Key', 'Software\RemoteX\Installer')
        $xml.WriteAttributeString('Name', $hash)
        $xml.WriteAttributeString('Type', 'integer')
        $xml.WriteAttributeString('Value', '1')
        $xml.WriteAttributeString('KeyPath', 'yes')
        $xml.WriteEndElement()
        $xml.WriteEndElement()
    }
    foreach ($child in Get-ChildItem -LiteralPath $Folder.FullName -Directory | Sort-Object Name) {
        if (-not (Get-ChildItem -LiteralPath $child.FullName -File -Recurse | Select-Object -First 1)) { continue }
        $xml.WriteStartElement('Directory')
        $relative = [System.IO.Path]::GetRelativePath($stage, $child.FullName)
        $hash = [Convert]::ToHexString([System.Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($relative))).Substring(0,30)
        $xml.WriteAttributeString('Id', "D_$hash")
        $xml.WriteAttributeString('Name', $child.Name)
        Write-Contents $child
        $xml.WriteEndElement()
    }
}

try {
    $xml.WriteStartElement('Wix', $namespace)
    $xml.WriteStartElement('Package')
    $xml.WriteAttributeString('Name', 'RemoteX')
    $xml.WriteAttributeString('Manufacturer', 'RemoteX')
    $xml.WriteAttributeString('Version', '0.4.5')
    $xml.WriteAttributeString('UpgradeCode', 'f4a1d046-562b-4f29-87b2-48144c503c35')
    $xml.WriteAttributeString('Scope', 'perUser')
    $xml.WriteStartElement('MajorUpgrade')
    $xml.WriteAttributeString('DowngradeErrorMessage', 'A newer RemoteX version is already installed.')
    $xml.WriteEndElement()
    $xml.WriteStartElement('MediaTemplate')
    $xml.WriteAttributeString('EmbedCab', 'yes')
    $xml.WriteEndElement()
    $xml.WriteStartElement('StandardDirectory')
    $xml.WriteAttributeString('Id', 'LocalAppDataFolder')
    $xml.WriteStartElement('Directory')
    $xml.WriteAttributeString('Id', 'INSTALLFOLDER')
    $xml.WriteAttributeString('Name', 'RemoteX')
    Write-Contents (Get-Item -LiteralPath $stage)
    $xml.WriteEndElement()
    $xml.WriteEndElement()
    $xml.WriteStartElement('StandardDirectory')
    $xml.WriteAttributeString('Id', 'ProgramMenuFolder')
    $xml.WriteEndElement()
    $xml.WriteStartElement('Feature')
    $xml.WriteAttributeString('Id', 'Main')
    foreach ($componentId in $componentIds) {
        $xml.WriteStartElement('ComponentRef')
        $xml.WriteAttributeString('Id', $componentId)
        $xml.WriteEndElement()
    }
    $xml.WriteEndElement()
    $xml.WriteEndElement()
    $xml.WriteEndElement()
} finally { $xml.Dispose() }

$arguments = @('build', '-arch', 'x64', '-out', $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFile), $source)
if ([IO.Path]::GetExtension($Wix) -eq '.dll') {
    Invoke-Checked dotnet (@($Wix) + $arguments)
} else {
    Invoke-Checked $Wix $arguments
}



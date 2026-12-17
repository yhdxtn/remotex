#Requires -RunAsAdministrator
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ClientRoot,
    [Parameter(Mandatory)][string]$Owner,
    [string]$Origin = 'https://remotex.astrogate.online'
)

$ErrorActionPreference = 'Stop'
$platform = [Uri]$Origin
if (!$platform.IsAbsoluteUri -or $platform.Scheme -ne 'https' -or $platform.UserInfo -or
    $platform.PathAndQuery -ne '/' -or $platform.Fragment) {
    throw 'Origin must be an HTTPS origin, such as https://remotex.astrogate.online.'
}
$Origin = $platform.GetLeftPart([UriPartial]::Authority)
$sid = ([Security.Principal.NTAccount]::new($Owner)).Translate([Security.Principal.SecurityIdentifier]).Value
$bin = Join-Path (Resolve-Path -LiteralPath $ClientRoot).ProviderPath 'App\bin'
foreach ($file in 'rxlink.exe', 'sunshine\sunshine.exe') {
    if (!(Test-Path -LiteralPath (Join-Path $bin $file) -PathType Leaf)) {
        throw "The extracted RemoteX package is missing $file."
    }
}
if (Get-ChildItem -LiteralPath (Join-Path $bin 'sunshine') -Recurse -Attributes ReparsePoint) {
    throw 'The Sunshine runtime contains a filesystem link.'
}

function Set-PrivateDirectory([string]$Path) {
    $directory = [IO.Directory]::CreateDirectory($Path)
    if ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Filesystem links are unsupported at $Path."
    }
    $acl = [Security.AccessControl.DirectorySecurity]::new()
    $acl.SetSecurityDescriptorSddlForm('O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)')
    Set-Acl -LiteralPath $directory.FullName -AclObject $acl
}

$name = 'RemoteXSecureDesktop'
$root = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'RemoteX Secure Desktop'
Set-PrivateDirectory $root
$generation = Join-Path $root ([Guid]::NewGuid().ToString('N'))
Set-PrivateDirectory $generation
Set-PrivateDirectory (Join-Path $generation 'runtime')
Copy-Item -LiteralPath (Join-Path $bin 'rxlink.exe') -Destination $generation
Copy-Item -LiteralPath (Join-Path $bin 'sunshine') -Destination $generation -Recurse
$exe = Join-Path $generation 'rxlink.exe'
$image = '"{0}" --desktop-service {1} {2}' -f $exe, $sid, $Origin

$prior = Get-CimInstance -ClassName Win32_Service -Filter "Name='$name'"
if ($prior) {
    if ($prior.StartName -ne 'LocalSystem' -or !$prior.PathName.StartsWith('"' + $root + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw 'An unrelated service already uses the RemoteX service name.'
    }
    $wasRunning = $prior.State -eq 'Running'
    Stop-Service -Name $name
    try {
        $result = Invoke-CimMethod -InputObject $prior -MethodName Change -Arguments @{PathName=$image; StartMode='Automatic'}
        if ($result.ReturnValue) { throw "Updating the service failed ($($result.ReturnValue))." }
        Start-Service -Name $name
    } catch {
        $null = Invoke-CimMethod -InputObject $prior -MethodName Change -Arguments @{PathName=$prior.PathName; StartMode=$prior.StartMode}
        if ($wasRunning) { Start-Service -Name $name }
        throw
    }
} else {
    $null = New-Service -Name $name -BinaryPathName $image -StartupType Automatic `
        -DisplayName 'RemoteX Secure Desktop' -Description 'Provides Windows console access for authorized RemoteX sessions.'
    try { Start-Service -Name $name }
    catch { $null = & sc.exe delete $name; throw }
}
Get-Service -Name $name

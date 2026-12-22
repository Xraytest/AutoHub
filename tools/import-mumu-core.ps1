# Import a stopped, trusted Android 12 instance. Never execute anything from Source.
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$Source,
    [ValidateRange(0,255)][int]$Index = 0,
    [string]$Build = (Join-Path $PSScriptRoot '..\build')
)
$ErrorActionPreference = 'Stop'
$Source = (Resolve-Path -LiteralPath $Source).ProviderPath
$Build = (Resolve-Path -LiteralPath $Build).ProviderPath
$dest = Join-Path $Build 'AutoHubData\emulators\mumu-core'
if (Test-Path -LiteralPath $dest) { throw "Refusing to overwrite $dest" }
if (!(Test-Path -LiteralPath "$Build\AutoHub.exe" -PathType Leaf)) { throw 'Not a AutoHub build' }
if (Get-Process MuMuVMMHeadless,MuMuNxDevice -ErrorAction SilentlyContinue) { throw 'Stop MuMu first' }
$engine = Join-Path $Source 'nx_device\12.0'
$old = "MuMuPlayer-12.0-$Index"
$vm = Join-Path $Source "vms\$old"
$name = "AutoHub-MuMu-$Index"
$doc = New-Object System.Xml.XmlDocument
$doc.XmlResolver = $null
$doc.Load("$vm\$old.nemu")
$machine = $doc.VirtualBox.Machine
if ($machine.name -ne $old -or $machine.Snapshot -or $machine.stateFile) { throw 'Unsupported or saved VM' }
$devices = @('d3dcompiler_47.dll','d3dcompiler_dxc_bridge.dll','dxcompiler.dll','libEGL.dll',
             'libExternal.dll','libGLESv2.dll','libMediaCodec.dll','libRenderer.dll',
             'nrd_renderer_ipc.dll','VaddressDevice.dll','vcomp140.dll')
$disks = @($machine.MediaRegistry.HardDisks.HardDisk)
if ($disks.Count -ne 3) { throw 'Expected system, data and OTA disks' }
$src = @{'system.vdi'="$engine\vms\MuMuPlayer-12.0-base\system.vdi"; 'data.vdi'="$vm\data.vdi"; 'ota.vdi'="$vm\ota.vdi"}
$staging = "$dest.import-$([guid]::NewGuid())"
$target = "$staging\vms\$name"
try {
    [void][IO.Directory]::CreateDirectory($target)
    [void][IO.Directory]::CreateDirectory("$staging\device")
    foreach ($lib in $devices) { [IO.File]::Copy("$engine\device\$lib", "$staging\device\$lib") }
    foreach ($disk in $disks) {
        $key = [IO.Path]::GetFileName($disk.location)
        if (!$src.ContainsKey($key) -or $disk.HardDisk) { throw 'Unexpected disk or snapshot' }
        $path = "$target\$key"
        $disk.location = $key
        if ($key -eq 'system.vdi') { $path = "$staging\$key"; $disk.location = "$dest\$key".Replace('\','/') }
        [IO.File]::Copy($src[$key], $path)
        # Bind the copied medium's creation UUID, not the shell's transient registry ID.
        $stream = [IO.File]::OpenRead($path)
        try {
            $reader = New-Object IO.BinaryReader($stream)
            $stream.Position = 64
            if ($reader.ReadUInt32() -ne 3201962111L) { throw "Not a VDI: $key" }
            $stream.Position = 392
            $id = [guid]::new($reader.ReadBytes(16)).ToString('B')
        } finally { $stream.Dispose() }
        $image = @($machine.Hardware.StorageControllers.StorageController.AttachedDevice.Image | Where-Object { $_.uuid -eq $disk.uuid })
        if ($image.Count -ne 1) { throw "Invalid attachment: $key" }
        $image[0].uuid = $disk.uuid = $id
    }
    $machine.name = $name
    $machine.uuid = [guid]::NewGuid().ToString('B')
    $keys = @($machine.ExtraData.ExtraDataItem | ForEach-Object { $_.name })
    foreach ($key in 'VBoxInternal/PDM/Devices/VAddressDevice/Path',
                     'VBoxInternal/Devices/VAddressDevice/0/Config/machine_name',
                     'VBoxInternal/Devices/VAddressDevice/0/Config/instance_name') {
        if (@($keys | Where-Object { $_ -eq $key }).Count -ne 1) { throw "Missing or duplicate VM property: $key" }
    }
    foreach ($item in $machine.ExtraData.ExtraDataItem) {
        switch ($item.name) {
            'VBoxInternal/PDM/Devices/VAddressDevice/Path' { $item.value = "$dest\device\VaddressDevice.dll" }
            'VBoxInternal/Devices/VAddressDevice/0/Config/machine_name' { $item.value = $name }
            'VBoxInternal/Devices/VAddressDevice/0/Config/instance_name' { $item.value = "ginstance$([DateTime]::UtcNow.Ticks)" }
            default { if ($item.value -notmatch '^\d+$') { throw "Unsupported extra data: $($item.name)" } }
        }
    }
    $hw = $machine.Hardware
    if ($hw.SharedFolders) { [void]$hw.RemoveChild($hw.SharedFolders) }
    $nat = $hw.Network.Adapter.NAT
    foreach ($rule in @($nat.Forwarding)) {
        if ($rule.name -ne 'ADB_PORT') { [void]$nat.RemoveChild($rule) }
        else { $rule.hostip = '127.0.0.1' }
    }
    if (@($nat.Forwarding).Count -ne 1 -or $nat.Forwarding.guestport -ne '5555') { throw 'Invalid ADB forwarding' }
    if ($nat.Forwarding.hostport -notmatch '^\d{1,5}$' -or [int]$nat.Forwarding.hostport -lt 1024 -or [int]$nat.Forwarding.hostport -gt 65535 -or
        $nat.Forwarding.proto -ne '1') { throw 'Invalid TCP host port' }
    $doc.Save("$target\$name.nemu")
    [IO.Directory]::Move($staging, $dest)
    Write-Output "Core files imported to $dest. Android boot not tested."
} finally {
    if ([IO.Directory]::Exists($staging) -and $staging.StartsWith("$dest.import-") -and
        [IO.Path]::GetDirectoryName($staging) -eq [IO.Path]::GetDirectoryName($dest)) {
        [IO.Directory]::Delete($staging, $true)
    }
}

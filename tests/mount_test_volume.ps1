# Use only the new local VHD made by disk_pressure.py, never a host volume.
$ErrorActionPreference='Stop'
$image=Get-Item -LiteralPath $env:STUDIO_VHD
if ($image.Name -ne 'limited.vhd' -or $image.Length -ne 33554944 -or $image.Directory.Name -notlike 'SSTest-*') {throw 'Unexpected image'}
if ((Get-DiskImage -ImagePath $image.FullName).Attached) {throw 'Already attached'}
$mounted=Mount-DiskImage -ImagePath $image.FullName -StorageType VHD -Access ReadWrite -NoDriveLetter -PassThru
try {
    $volumes=@($mounted | Get-Disk | Get-Partition | Get-Volume | Where-Object {
        $_.FileSystemLabel -eq $env:STUDIO_LABEL -and $_.Size -le 33554432 -and $_.SizeRemaining -le 32768
    })
    if ($volumes.Count -ne 1) {throw 'Expected the private test volume'}
    $guid=$volumes[0].Path.TrimEnd('\')
    python tests/disk_pressure.py $env:STUDIO_CLI --mounted $guid $env:STUDIO_LABEL $env:STUDIO_MARKER $image.DirectoryName
    if($LASTEXITCODE){throw 'Space test failed'}
} finally {
    Dismount-DiskImage -ImagePath $image.FullName -ErrorAction Stop | Out-Null
    Write-Output 'Detached the private VHD'
}

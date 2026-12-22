param([Parameter(Mandatory=$true)][string]$Package)
$ErrorActionPreference='Stop'
$folder=(Resolve-Path -LiteralPath "$Package/bin").Path
$finder = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $finder -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$tool = Get-ChildItem -Path "$vs/VC/Tools/MSVC/*/bin/Hostx64/x64/dumpbin.exe" |
    Sort-Object FullName -Descending | Select-Object -First 1
if (!$tool) {throw 'Missing dumpbin'}
$files=Get-ChildItem -LiteralPath $folder -Recurse -File | Where-Object { $_.Extension -in '.dll','.exe' }
$system=@{}
$local=@{}
foreach($file in $files) {
    $lines=& $tool.FullName /nologo /dependents $file.FullName
    if ($LASTEXITCODE) {throw "Cannot check $($file.Name)"}
    foreach($line in $lines) {
        if ($line -notmatch '^\s+([a-zA-Z0-9._-]+\.dll)\s*$') {continue}
        $name=$Matches[1]
        if (Test-Path -LiteralPath "$folder/$name") {$local[$name]=$true; continue}
        if ($name -match '^(api-ms-|ext-ms-)') {continue}
        if ($name -match '^(msvcp14|vcruntime14|concrt14|qt6|opencv_)' -or
            !(Test-Path -LiteralPath "$env:SystemRoot/System32/$name")) {
            throw "Unresolved packaged dependency $name for $($file.Name)"
        }
        $system[$name]=$true
    }
}
if ($local.Count -lt 10) {throw "No reliable import listing"}
Write-Output ("Host DLLs: "+(($system.Keys|Sort-Object) -join ' '))
Write-Output ("App DLLs: "+(($local.Keys|Sort-Object) -join ' '))
Write-Output "PASS $($files.Count) PE files, app-local VC runtime and Qt imports"

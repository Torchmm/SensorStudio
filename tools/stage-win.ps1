param(
    [string]$Build = "build/windows",
    [string]$Deps = "build/deps",
    [string]$Vcpkg = "$env:VCPKG_ROOT/installed/x64-windows"
)
$ErrorActionPreference = "Stop"
$dest = "$Build/Release"

if (Test-Path -LiteralPath $dest -PathType Leaf) {
    throw "输出目录被同名文件占用：$dest"
}

New-Item -ItemType Directory -Path $dest -Force | Out-Null
foreach ($dir in @("platforms", "imageformats", "styles")) {
    New-Item -ItemType Directory -Path (Join-Path $dest $dir) -Force | Out-Null
}

$qt = "$Deps/6.8.1/msvc2022_64"
# App-local release runtime from the existing Visual Studio redistributables.
$finder = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $finder -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$crt = Get-ChildItem -LiteralPath (Join-Path $vs 'VC/Redist/MSVC') -Directory |
    Where-Object { $_.Name -match '^14\.\d+\.\d+$' } |
    Sort-Object { [version]$_.Name } -Descending |
    ForEach-Object { Join-Path $_.FullName 'x64/Microsoft.VC143.CRT' } |
    Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (!$crt) {throw 'Missing Visual Studio x64 VC143 CRT redistributables'}
foreach ($name in 'concrt140','msvcp140','msvcp140_1','msvcp140_2','msvcp140_atomic_wait','msvcp140_codecvt_ids','vcruntime140','vcruntime140_1') {
    Copy-Item -LiteralPath "$crt/$name.dll" -Destination $dest
}
foreach ($name in 'opencv_core4','opencv_imgproc4','opencv_features2d4','opencv_flann4','bz2','jpeg62','libpng16','lz4','sqlite3','zlib1','zstd') {
    Copy-Item -LiteralPath "$Vcpkg/bin/$name.dll" -Destination $dest
}
foreach ($name in 'brotlicommon','brotlidec','brotlienc','hwy','jxl','jxl_cms','jxl_threads','yaml-cpp') {
    Copy-Item -LiteralPath "$Deps/Library/bin/$name.dll" -Destination $dest
}
foreach ($name in 'Core','Gui','Widgets','Concurrent','OpenGL','OpenGLWidgets') {
    Copy-Item -LiteralPath "$qt/bin/Qt6$name.dll" -Destination $dest
}
foreach ($plugin in 'platforms/qwindows','platforms/qoffscreen','imageformats/qjpeg') {
    Copy-Item -LiteralPath "$qt/plugins/$plugin.dll" -Destination "$dest/$plugin.dll"
}
foreach ($name in 'sbin_replay','sbin_ordered','sbin_input','sbin_fusion','sbin_orbvi') {
    Copy-Item -LiteralPath "$Build/sdk/Release/$name.exe" -Destination $dest
}


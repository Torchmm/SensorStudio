param([Parameter(Mandatory=$true)][string]$Package,[string]$Build='build/verify-package')
$ErrorActionPreference='Stop'
$pkg=(Resolve-Path -LiteralPath $Package).Path.Replace('\','/')
$env:PATH="$pkg/bin;$env:PATH"
cmake -S "$pkg/tests/sdk_consumer" -B $Build -G 'Visual Studio 17 2022' -A x64 "-DCMAKE_PREFIX_PATH=$pkg/sdk" -DCONSUME_INSTALLED=ON
if($LASTEXITCODE){throw "config"}
cmake --build $Build --config Release --parallel 3
if($LASTEXITCODE){throw "build"}
Select-String -Path "$Build/CMakeCache.txt" -Pattern '^(SlamBin_DIR|SlamBin_JXL|SlamBin_ZSTD|JPEG_LIBRARY_RELEASE|PNG_LIBRARY_RELEASE|ZLIB_LIBRARY_RELEASE):' | ForEach-Object {
    if(-not $_.Line.Contains($pkg)){throw "Unexpected local dependency $($_.Line)"}
    $_.Line
}
$ctest=(Get-Command ctest.exe).Source
$original=$env:PATH
try {
    $env:PATH="$pkg/bin;$env:SystemRoot/System32"
    & $ctest --test-dir $Build -C Release --output-on-failure
    if($LASTEXITCODE){throw "consumer failed"}
} finally {$env:PATH=$original}


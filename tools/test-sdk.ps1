param([string]$Prefix,[string[]]$Variants=@('imu','lio','vio','full'),[string]$Root="build/matrix")
$ErrorActionPreference="Stop"
function Invoke-CheckedBuild([string]$Program,[string[]]$Parameters) {
 & $Program @Parameters
 if ($LASTEXITCODE) {throw "$Program failed with code $LASTEXITCODE"}
}
foreach($v in $Variants){
 $im=($v -in 'vio','full')
 $pc=($v -in 'lio','full')
 $flags=@("-DCMAKE_PREFIX_PATH=$Prefix","-DSBIN_IMAGES=$im","-DSBIN_CLOUD=$pc","-G","Visual Studio 17 2022","-A","x64")
 $source="$Root/$v/sdk"
 $stage="$Root/$v/stage"
 $dest="$Root/$v/moved"
 $install=(Join-Path $PWD $dest)
 foreach($mode in 'sdk','source','installed'){
  "$v $mode"
  $buildDir="$Root/$v/$mode"
  $src=if($mode -eq 'sdk'){'sdk'}else{'tests/sdk_consumer'}
  $options=if($mode -eq 'installed'){@('-DCONSUME_INSTALLED=ON',"-DSlamBin_DIR=$install/lib/cmake/SlamBin")}else{@()}
  Invoke-CheckedBuild cmake (@('-S',$src,'-B',$buildDir)+$flags+$options)
  Invoke-CheckedBuild cmake @('--build',$buildDir,'--config','Release','--parallel','5')
  Invoke-CheckedBuild ctest @('--test-dir',$buildDir,'-C','Release','--output-on-failure')
  if($mode -eq 'sdk'){
    Invoke-CheckedBuild cmake @('--install',$source,'--config','Release','--prefix',$stage)
    New-Item -ItemType Directory -Force $dest | Out-Null
    Copy-Item "$stage/*" $dest -Recurse -Force
  }
 }
}

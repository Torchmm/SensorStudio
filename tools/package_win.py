"""Assemble a fresh local preview. Run stage-win.ps1 and install sdk first."""
import os,sys,shutil,hashlib,json,subprocess,tarfile,zipfile,zstandard
from pathlib import Path
d=Path(sys.argv[1]).resolve()
d.mkdir(parents=True,exist_ok=False)
def copy(src,dst):
    p=d/dst
    p.parent.mkdir(parents=True,exist_ok=True)
    if Path(src).is_dir():shutil.copytree(src,p)
    else:shutil.copy2(src,p)
copy("build/windows/Release","bin")
copy('tools/verify-dlls.ps1','tools/verify-dlls.ps1')
copy("tools/verify-package.ps1","tools/verify-package.ps1")
copy("build/windows/sdk/Release/sbin_bench.exe","bin/sbin_bench.exe")
# A stale consumer linked against the 1.1 reader cannot open the new fixtures.
copy("build/v12-installed/Release/offline_consumer.exe","bin/offline_consumer.exe")
copy("build/release-sdk","sdk")
vcpkg=Path(os.environ['VCPKG_ROOT'])/'installed/x64-windows'
for name in ['zlib','libpng16','jpeg','zstd']:
    copy(vcpkg/'lib'/(name+'.lib'),'sdk/lib/'+name+'.lib')
copy('build/deps/Library/lib/jxl.lib','sdk/lib/jxl.lib')
for name in ['zlib','zconf','png','pngconf','pnglibconf','jconfig','jerror','jmorecfg','jpeglib']:
    copy(vcpkg/'include'/(name+'.h'),'sdk/include/'+name+'.h')
copy('sdk/README.md','sdk/README.md')
for version in ('1.1','1.2'):
    name=f'SlamBin_v{version}.md'
    copy('contracts/'+name,'sdk/docs/'+name)
for name in ['benchmark.csv','import.png','conflict.png','imu-editor.png','camera-detail.png','imu-detail.png','chooser.png','receipt.png','cache-matrix.csv','cache-steady.csv','bounded-memory.csv','endurance-memory.csv','analysis.png','conversion.png','budget.png','header.csv','record.csv','header.json','record.json','samples8.json','tunnel.json','four.png','inertial.png','single.png','lidars.png','metrics.log','accept9.log','final9.log','images.log','portable-sdk.log','bridges.log','field9.log','viewer.png','diagnostics.png','compare.png','export.png','parity.log','native.log','field-fast.log','release.log','layouts.log','matrix.log','m9.log','m8.log','m7.log']:
    p=Path('docs/evidence')/name
    if p.exists():
        if p.suffix=='.log':
            value=p.read_text(encoding='utf-8',errors='replace')
            for prefix in [str(Path.cwd()),Path.cwd().as_posix(),str(Path.home()),Path.home().as_posix(),str(vcpkg),vcpkg.as_posix()]:
                value=value.replace(prefix,'<local>')
            (d/p).parent.mkdir(parents=True,exist_ok=True)
            (d/p).write_text(value,encoding='utf-8')
        else:copy(p,p)
copy("sdk/examples","sdk/examples")
copy("tests/sdk_consumer","tests/sdk_consumer")
# A packaged SDK has no build tree. Select installed consumption by default.
config=d/'tests/sdk_consumer/CMakeLists.txt'
config.write_text(config.read_text().replace('once available" OFF','once available" ON'),encoding='utf8')
copy("build/licenses","licenses")
copy("examples","examples")
for item in ["README.md","tools/windows-lock.json","docs/ACCEPTANCE.csv","docs/PROGRESS.md","fixtures/reference.sbin","fixtures/tunnel_demo.jpg","fixtures/reference_compact.sbin","fixtures/reference_clip.sbin","fixtures/imu.csv","fixtures/trial.bag","fixtures/trial_db3"]:
    copy(item,item)
for item in ["docs/GUIDE.md","apps/adapters/ros_export.py","apps/adapters/requirements.txt","docs/RELEASE.md"]:
    if Path(item).exists():copy(item,item)
for pkg in ['opencv4','bzip2','libjpeg-turbo','libpng','lz4','sqlite3','zlib','zstd']:
    copy(Path(os.environ['VCPKG_ROOT'])/'installed/x64-windows/share'/pkg/'copyright','licenses/'+pkg+'.txt')
for path in Path('build/deps').glob('*.conda'):
    with zipfile.ZipFile(path) as z:
        info=next(m for m in z.namelist() if m.startswith('info-'))
        with z.open(info) as f,zstandard.ZstdDecompressor().stream_reader(f) as stream,tarfile.open(fileobj=stream,mode='r|') as tar:
            for m in tar:
                if m.isfile() and m.name.startswith("info/licenses/"):
                    (d/'licenses'/(path.stem+'-'+Path(m.name).name)).write_bytes(tar.extractfile(m).read())
for doc in ['docs/PROGRESS.md','sdk/README.md']:
    p=d/doc
    p.write_text(p.read_text(encoding='utf8').replace('H:/vcpkg','<vcpkg>'),encoding='utf8')
(d/'README.md').write_text('# SensorStudio · Windows x64 本地预览版\n\n启动 bin/sensorstudio_gui.exe，打开 fixtures/reference_v12.sbin，或导入 fixtures/trial.bag 和 fixtures/trial_db3。\n\n[操作与 SDK 接入](docs/GUIDE.md) · [验证范围](docs/RELEASE.md) · [验收表](docs/ACCEPTANCE.csv)\n',encoding='utf8')
env={k:v for k,v in os.environ.items() if not k.startswith(('QT_','CMAKE_','VCPKG'))}
env['PATH']=os.environ['SystemRoot']+'\\System32'
subprocess.run([d/'bin/sensorstudio.exe','convert','fixtures/reference_compact.sbin','--format','sbin',
                '--output','fixtures/reference_v12.sbin'],cwd=d,env=env,check=True,timeout=30)
def sha(p):
    with p.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
manifest=''.join(sha(p)+'  '+p.relative_to(d).as_posix()+'\n' for p in sorted(d.rglob('*')) if p.is_file())
(d/'SHA256SUMS').write_text(manifest,encoding='utf8',newline='\n')
print('files',len(manifest.splitlines()))
for args in [('sensorstudio','verify','fixtures/reference_v12.sbin','--full'),
             ('offline_consumer','fixtures/reference_v12.sbin','lvio'),
             ('sbin_ordered','fixtures/reference_v12.sbin','3'),
             ('sensorstudio','verify','fixtures/reference_compact.sbin','--full'),('offline_consumer','fixtures/reference_compact.sbin','lvio'),('sbin_ordered','fixtures/reference_clip.sbin','3'),('sbin_fusion','fixtures/reference_compact.sbin','palvio')]:
    subprocess.run([d/'bin'/(args[0]+'.exe'),*args[1:]],cwd=d,env=env,check=True,timeout=20)
print('PASS isolated runtime path')

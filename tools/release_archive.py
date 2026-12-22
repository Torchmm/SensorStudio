"""Finalize a staged local package, scrub evidence paths and verify every ZIP entry."""
import hashlib, re, sys, zipfile
from pathlib import Path

d=Path(sys.argv[1]).resolve()
assert d.parent==Path('dist').resolve() and (d/'SHA256SUMS').is_file()
zip_path=d.with_suffix('.zip')
if zip_path.exists():raise FileExistsError(zip_path)

def clean(s):
    s=s.replace(str(Path.cwd()),'<project>').replace(Path.cwd().as_posix(),'<project>')
    s=s.replace(str(Path.home()),'<home>').replace(Path.home().as_posix(),'<home>')
    s=re.sub(r'[A-Za-z]:[/\\][^\r\n]*?SensorStudio_Full_Codex_V2\.0[/\\]SensorStudio_Full_Codex_V2\.0','<project>',s)
    s=re.sub(r'\d{4}-\d\d-\d\d-\d\d-\d\d-\d\d\.bag','recording.bag',s)
    return s.replace('H:/vcpkg','<vcpkg>').replace('H:\\vcpkg','<vcpkg>')

for name in ['PROGRESS.md','ACCEPTANCE.csv','RELEASE.md','GUIDE.md','DECISIONS.md','PERFORMANCE.md']:
    p=Path('docs')/name
    (d/p).write_text(clean(p.read_text(encoding='utf8')),encoding='utf8')
for name in ("endurance-memory.csv","bounded-memory.csv","cache-steady.csv"):
    csv_path=Path("docs/evidence")/name
    if csv_path.exists():
        (d/csv_path).write_bytes(csv_path.read_bytes())
for p in Path('docs/evidence').glob('*.log'):
    if p.name in {'field.log','baseline.log','base-win.log','m0.log','m3-core.log','m4-core.log','disk-full.log','disk-full-ps7.log','disk-before.log','volume-before.log'}:
        continue
    value=clean(p.read_text(encoding='utf8',errors='replace'))
    if 'BaiduSyncdisk' not in value and 'Administrator' not in value:
        (d/p).write_text(value,encoding='utf8')
for p in (d/'docs').rglob('*'):
    if p.suffix in ('.md','.log','.csv','.json'):
        clean_value=clean(p.read_text(encoding='utf8'))
        assert 'BaiduSyncdisk' not in clean_value and 'Users\\Administrator' not in clean_value,p
        p.write_text(clean_value,encoding='utf8')
def sha(path):
    with path.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
files=sorted(p for p in d.rglob('*') if p.is_file() and p!=d/'SHA256SUMS')
lines={p.relative_to(d).as_posix():sha(p) for p in files}
(d/'SHA256SUMS').write_text(''.join(h+'  '+k+'\n' for k,h in lines.items()),encoding='utf8',newline='\n')
with zipfile.ZipFile(zip_path,'x',compression=zipfile.ZIP_DEFLATED,compresslevel=6) as z:
    for name in [*lines,'SHA256SUMS']:
        z.write(d/name,d.name+'/'+name)
with zipfile.ZipFile(zip_path) as z:
    assert z.testzip() is None
    assert z.read(d.name+'/SHA256SUMS')==(d/'SHA256SUMS').read_bytes()
    for name,h in lines.items():
        assert hashlib.sha256(z.read(d.name+'/'+name)).hexdigest()==h
digest=sha(zip_path)
zip_path.with_suffix('.zip.sha256').write_text(digest+'  '+zip_path.name+'\n',encoding='ascii')
print('Verified',len(lines),'files + manifest, bytes',zip_path.stat().st_size,'sha256',digest)

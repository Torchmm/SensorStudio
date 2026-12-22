"""Small, independent acceptance check for the future CLI. Requires Python 3.10+.
Self-test covers reference outputs only. It never stands in for a product test.
"""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
from slambin import decode, require

root = Path(__file__).resolve().parents[1]
fixtures = root / 'fixtures'
expected = json.loads((fixtures / 'expected.json').read_text(encoding='utf8'))

def catalog(data):
    rows = data['topics']
    want = {r['topic']:(r['normalized_type'], r['count']) for r in expected['topics']}
    got = {r['topic']:(r['normalized_type'], int(r['count'])) for r in rows}
    require(len(rows)==len(want) and got==want,'wrong catalog')

def compare(path, clipped, ros1=False):
    gold = decode((fixtures / ('reference_clip.sbin' if clipped else 'reference.sbin')).read_bytes())
    result = decode(path.read_bytes())
    by_id = {r[0]:r[1:] for r in result}
    require(set(by_id)=={r[0] for r in gold}, 'output channels')
    for name,kind,meta,rows in gold:
        k,m,records = by_id[name]
        require(kind==k and records==rows, name+' ordinal/time/payload')
        for field in ['source_topic','source_type','time_source','clock_id']:
            require(m[field]==meta[field],name+' '+field)
        require(m['source_encoding']==('ros1' if ros1 else 'cdr'),name+' encoding')
        for field,value in meta['layout'].items():
            require(m['layout'].get(field)==value,name+' layout '+field)
    return sum(len(r[-1]) for r in result)

def run(exe, *args):
    subprocess.run([str(exe), *map(str,args)],check=True,timeout=180)

def product(exe):
    with tempfile.TemporaryDirectory(prefix='sbin_cli_') as tmp:
        work = Path(tmp)
        for key,src in [('ros1',fixtures/'trial.bag'),('ros2',fixtures/'trial_db3')]:
            cat = work / (key+'.json')
            run(exe,'inspect',src,'--json',cat)
            catalog(json.loads(cat.read_text(encoding='utf8')))
            for name in ['export','clip']:
                dest = work / (key+'_'+name+'.sbin')
                job = json.loads((root/'examples'/(name+'.json')).read_text(encoding='utf8'))
                job.update(source=str(src),mapping=str(root/'examples/mapping.yaml'),output=str(dest))
                spec = work / (key+'_'+name+'.json')
                spec.write_text(json.dumps(job,ensure_ascii=False),encoding='utf8')
                run(exe,'convert','--job',spec)
                run(exe,'verify',dest,'--full')
                print('PASS',key,name,compare(dest,name=='clip',key=='ros1'))

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    g=ap.add_mutually_exclusive_group(required=True)
    g.add_argument('--exe',type=Path)
    g.add_argument('--self-test',action='store_true')
    a=ap.parse_args()
    if a.self_test:
        catalog(expected)
        require(compare(fixtures/'reference.sbin',False)==517,'full')
        require(compare(fixtures/'reference_clip.sbin',True)==127,'clip')
        try: compare(fixtures/'reference.sbin',True)
        except ValueError: pass
        else: raise RuntimeError('wrong clip accepted')
        print('PASS reference checks only. Product CLI has not been run.')
    else: product(a.exe.resolve(strict=True))

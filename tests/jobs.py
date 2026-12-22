import json,sys,subprocess,tempfile
from pathlib import Path
sys.path.insert(0,str(Path("tools").resolve()))
from slambin import decode

def cli(*args,code=0):
    p=subprocess.run([sys.argv[1],*args],capture_output=True,timeout=30)
    assert p.returncode==code,(p.stdout,p.stderr)
    return json.loads(p.stdout or p.stderr)
with tempfile.TemporaryDirectory() as d:
    root=Path(d)
    batch=json.loads(Path('examples/batch.json').read_bytes())
    batch['template']['mapping']=str(Path("examples/mapping.yaml").resolve())
    for i,item in enumerate(batch['items']):
        item.update(source=str(Path("fixtures/trial.bag").resolve()),output=f"slice{i}.sbin")
    batch['items'].insert(1,dict(source="missing.bag",output="bad.sbin"))
    spec=root/'list.json'
    spec.write_text(json.dumps(batch))
    stats=cli('batch','--job',spec,code=5)
    assert [i['status'] for i in stats['items']]==['complete','failed','complete'],stats
    assert not (root/'bad.sbin').exists()
    stats=cli('batch','--job',spec,'--resume',code=5)
    assert [i['status'] for i in stats['items']]==['verified','failed','verified'],stats
    plan=json.loads(Path('examples/merge.json').read_bytes())
    sources={}
    total=0
    for i,item in enumerate(plan['sources']):
        item['path']=f'slice{i}.sbin'
        for name,kind,meta,rows in decode((root/item['path']).read_bytes()):
            for row in rows:
                sources[item['source_id'],name,str(row[0])]=row[1:]
                total+=1
    plan['output']='output.sbin'
    spec.write_text(json.dumps(plan))
    result=cli('merge','--job',spec)
    assert int(result['written'])==total
    cli('verify',root/'output.sbin','--full')
    for name,kind,meta,rows in decode((root/'output.sbin').read_bytes()):
        for n,row in enumerate(rows):
            layout={**meta['layout'],**meta.get('overrides',{}).get(str(n),{})}
            assert row[0]==n and row[1:]==sources.pop((layout['source_id'],name,layout['source_ordinal']))
    assert not sources
    plan.update(clock_id='different',output='conflict.sbin')
    spec.write_text(json.dumps(plan))
    cli('merge','--job',spec,code=2)
    assert not (root/'conflict.sbin').exists()
    print('PASS batch isolation, verified resume, segmented merge and exact provenance',total)

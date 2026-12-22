import hashlib,sys,tempfile,subprocess,shutil,sqlite3
from contextlib import closing
from pathlib import Path
source=Path('fixtures/trial.bag')
before=hashlib.sha256(source.read_bytes()).digest()
with tempfile.TemporaryDirectory() as dest:
    for case in ('nonalias','shadow','without'):
        copy=Path(dest)/(case+'.db3')
        shutil.copyfile('fixtures/trial_db3/trial_db3.db3',copy)
        with closing(sqlite3.connect(copy)) as con:
            con.execute("ALTER TABLE messages RENAME TO old")
            extra=',_rowid_ integer default 1' if case=='shadow' else ''
            suffix=' WITHOUT ROWID' if case=='without' else ''
            con.execute("CREATE TABLE messages(id INT primary key,topic_id INT,timestamp INT,data BLOB"+extra+")"+suffix)
            con.execute("INSERT INTO messages(id,topic_id,timestamp,data) SELECT id,topic_id,timestamp,data FROM old ORDER BY id DESC")
            con.commit()
    subprocess.run([sys.argv[1],dest],timeout=120,check=True)
assert hashlib.sha256(source.read_bytes()).digest()==before


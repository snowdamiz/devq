from cleanup import stop_fixture
import os,sys,tempfile,subprocess as sp,signal,shutil,time,pty,fcntl,termios,csv,json
from pathlib import Path
root=Path(__file__).resolve().parents[1]
children=[]
def make(name,*args,terminal=False):
    f=Path('bin')/name
    f.parent.mkdir(parents=True,exist_ok=True)
    if not f.exists():shutil.copy2(root/'build/worker',f)
    if terminal:
        master,slave=pty.openpty()
        def attach():
            os.setsid()
            fcntl.ioctl(slave,termios.TIOCSCTTY,0)
        p=sp.Popen([str(f),*args],stdin=slave,stdout=slave,stderr=slave,preexec_fn=attach)
        os.close(slave)
        p.terminal=master
    else:
        p=sp.Popen([str(f),*args],start_new_session=True)
    children.append(p);return p
def state(p):
    return sp.check_output(['ps','-p',str(p.pid),'-o','stat='],text=True).strip()
def check(fn,seconds=4):
    until=time.monotonic()+seconds
    while not fn():
        if time.monotonic()>until:
            if Path('status').exists():print(Path('status').read_text())
            print([(p.pid,p.args,state(p),nice(p)) for p in children if p.poll() is None])
            raise RuntimeError('condition timed out')
        time.sleep(.08)
def stopped(p):return state(p).startswith('T')
def nice(p):return os.getpriority(os.PRIO_PROCESS,p.pid)
def load(v):
    Path('meter.tmp').write_text(v);Path('meter.tmp').rename('meter')
def daemon():
    d=sp.Popen([root/'build/devqd-lab','serve'])
    children.append(d);time.sleep(.8);assert d.poll() is None;return d
def end(p):
    p.terminate()
    p.wait(timeout=3)
def ok(txt):print('PASS '+txt,flush=True)
normal='2 0 1 1 0.5'
stress='55 80 22 4 1'
with tempfile.TemporaryDirectory(prefix='devq-sandbox-') as tmp:
 os.chdir(tmp);Path('bin').mkdir()
 home=Path('agent home').resolve()
 (home/'.local/share/devq').mkdir(parents=True)
 (home/'.local/share/devq/devqd').symlink_to(root/'build/devqd')
 (home/'.local/state').mkdir()
 (home/'.local/state/devq').symlink_to(Path.cwd())
 env=dict(os.environ,HOME=str(home))
 def why(pid=None,code=0):
    args=[root/'devq','why','--json']+([str(pid)] if pid else [])
    result=sp.run(args,capture_output=True,text=True,env=env,timeout=3)
    assert result.returncode==code,result
    return json.loads(result.stdout)
 policy=sp.check_output([root/'build/devqd-lab','defaults'],text=True).replace('safety 240','safety 6')
 Path('policy').write_text(policy)
 try:
    load(stress)
    prior=make('old-task','memory')
    external=make('neutral','idle')
    external.send_signal(signal.SIGSTOP);check(lambda:stopped(external))
    d=daemon()
    sleeper=make('cassowary','idle')
    busy=make('cassowary','cpu','--token','SECRET-LAB-VALUE')
    mem=make('cassowary','memory')
    session=make('claude','memory')
    shell=make('zsh','memory')
    watch=make('spectator','memory','--watch')
    extra=make('unknown','memory','--session=private')
    app=make('Example.app/Contents/MacOS/Example','memory')
    term=make('prompt','memory',terminal=True)
    server=make('socketowner','socket')
    time.sleep(.9)
    for p in (sleeper,busy,mem):
        assert not stopped(p) and nice(p)==0
    ok('unfamiliar jobs receive a grace period under critical pressure')
    check(lambda:stopped(busy) and stopped(mem))
    assert not stopped(prior) and nice(prior)==0 and stopped(external)
    for p in (session,shell,watch,term,sleeper,extra,app):
        assert not stopped(p) and nice(p)==0
    ok('one unknown executable, three behaviors: CPU and memory queue, idle runs')
    ok('existing work, external stop, session, shell, watch, GUI and TTY protection')
    load(normal)
    check(lambda:not stopped(busy) and not stopped(mem))
    assert nice(busy)==10 and nice(mem)==10
    # Synchronize on the controller's observations. Process exit alone does
    # not mean the next scan has recorded both completed runs.
    def running_pair():
        report=Path('status').read_text()
        return all(f'{p.pid}  running ' in report for p in (busy,mem))
    check(running_pair,6)
    end(busy);end(mem)
    check(lambda:'Patterns 2 ' in Path('status').read_text(),6)
    end(d)
    records=Path('patterns').read_text()
    assert 'SECRET' not in records and 'cassowary' not in records and tmp not in records
    assert len(records.splitlines())==2,records
    ok('real CPU accounting and footprint learning, no command data in patterns')
    load(stress);d=daemon()
    repeat=make('cassowary','cpu','--token','DIFFERENT')
    check(lambda:stopped(repeat),1.35)
    assert not stopped(sleeper)
    ok('repeat prediction across daemon restart with new argument value')
    end(repeat)
    check(lambda:Path('held').read_text()=='')
    ok('cancelled waiting worker released on pending termination')
    for name in ('future-runner','newtool'):
        shutil.copy2(root/'build/worker',Path('bin')/name)
    runner=sp.Popen(['bin/future-runner','spawn'],start_new_session=True,stdout=sp.PIPE,text=True)
    children.append(runner)
    child=int(runner.stdout.readline())
    try:
        check(lambda:sp.check_output(['ps','-p',str(child),'-o','stat='],text=True).strip().startswith('T'))
        assert nice(runner)==0 and not stopped(runner)
        load(normal)
        check(lambda:os.getpriority(os.PRIO_PROCESS,child)==10)
    finally:
        if runner.poll() is None:
            os.kill(child,signal.SIGKILL)
            runner.wait(timeout=3)
        runner.stdout.close()
    ok('unregistered agent launching a worker directly, parent unaffected')
    Path('profiles').write_text('aster 1150 1\nsocketowner 1500 1\n')
    end(d);load(normal);d=daemon()
    a=make('aster','idle');time.sleep(.4);b=make('aster','idle');time.sleep(.25);c=make('aster','idle')
    check(lambda:stopped(b) and stopped(c) and not stopped(a))
    check(lambda:len(why()['workers'])==2)
    assert [(v['pid'],v['reason'],v['position']) for v in why()['workers']]==[(b.pid,'memory budget',1),(c.pid,'earlier worker ahead',2)]
    assert why(a.pid)['state']=='clear' and why(c.pid)['workers'][0]['position']==2
    assert why(external.pid)['state']=='clear'
    ok('exact memory and FIFO reasons, queue positions and external-stop exclusion')
    end(a);check(lambda:not stopped(b) and stopped(c))
    end(b);check(lambda:not stopped(c));end(c)
    ok('optional hints, memory reservations, FIFO release')
    load(stress);time.sleep(.35)
    with open('messages','w') as messages:
        wrapped=sp.Popen([root/'devq','run','--','bin/aster','gate'],env=env,stdout=sp.PIPE,
                         stderr=messages,text=True,start_new_session=True)
        children.append(wrapped)
        own=int(wrapped.stdout.readline())
        check(lambda:'Automatic resume' in Path('messages').read_text())
        assert not stopped(wrapped)
        assert why(wrapped.pid)['workers'][0]['pid']==own
        assert why(own)['workers'][0]['reason']=='critical memory pressure'
        assert why(os.getpid())['workers'][0]['pid']==own
        outsider=make('aster','idle')
        check(lambda:stopped(outsider))
        assert why(outsider.pid)['workers'][0]['position']==2
        assert len(why(wrapped.pid)['workers'])==1
        unqueued=sp.run([root/'devq','run','--','/bin/sh','-c','cat; pwd; exit 17'],
                        env=env,input="literal line\n",text=True,capture_output=True,timeout=3)
        assert unqueued.returncode==17 and not unqueued.stderr and unqueued.stdout.splitlines()==['literal line',str(Path.cwd())],unqueued
        load(normal)
        check(lambda:'hold cleared' in Path('messages').read_text())
        Path('finish').touch()
        out=wrapped.communicate(timeout=2)[0]
        assert wrapped.returncode==23 and out=='clean output\n'
        text=Path('messages').read_text()
        assert f'PID {own} queued' in text and f'PID {outsider.pid} ' not in text and 'critical memory pressure' in text
        check(lambda:not stopped(outsider))
        end(outsider)
    ok('live wait and resume notices only for the correct process tree, parent PID lookup')
    ok('empty stderr on unrelated commands, clean stdout, preserved stdin, working directory and exit status')
    load(stress);time.sleep(.4)
    cancel=sp.Popen([root/'devq','run','--','bin/aster','idle'],env=env,stderr=sp.PIPE,start_new_session=True)
    children.append(cancel)
    check(lambda:why(cancel.pid)['state']=='waiting')
    end(cancel)
    assert cancel.returncode==-signal.SIGTERM
    check(lambda:why()['state']=='clear')
    ok('cancelling a wrapped command while queued preserves termination status and releases the hold')
    sock=make('socketowner','socket');time.sleep(.65)
    assert not stopped(sock) and nice(sock)==0 and nice(server)==0
    other=make('aster','idle');check(lambda:stopped(other))
    end(d);check(lambda:not stopped(other));assert stopped(external)
    ok('no socket suspension, release on shutdown')
    d=daemon();worker=make('aster','idle');check(lambda:stopped(worker))
    check(lambda:why(worker.pid)['state']=='waiting')
    d.kill();d.wait(timeout=2);assert stopped(worker)
    assert why(worker.pid,3)['state']=='unknown'
    ok('a stale snapshot from a crashed controller cannot report a hold')
    d=daemon();check(lambda:why()['state']=='waiting' and why()['workers'][0]['pid']==worker.pid)
    time.sleep(1);assert stopped(worker) and stopped(external)
    ok('a new controller adopts paused work after a simulated crash')
    stop_fixture(worker);check(lambda:why()['state']=='clear')
    worker=make('aster','idle');check(lambda:stopped(worker))
    check(lambda:any(w['wait_seconds']>=6.2 for w in why(worker.pid)['workers']),9)
    assert stopped(worker) and why(worker.pid)['workers'][0]['reason']=='critical memory pressure'
    load(normal)
    check(lambda:not stopped(worker))
    assert not stopped(prior) and nice(prior)==0 and stopped(external)
    check(lambda:Path('held').read_text()=='')
    ok('expiry cannot override critical pressure, worker resumes on recovery')
    original=Path('policy').read_text()
    def reload_value(v):
        Path('policy').write_text(v);Path('reload').touch()
        check(lambda:not Path('reload').exists())
    changed='load 23 32\n'+original.split('\n',1)[1]
    reload_value(changed);assert Path('applied').read_text()==changed
    reload_value(changed.replace('23 32','55 32'))
    assert Path('rejected').exists() and Path('applied').read_text()==changed and d.poll() is None
    assert len(list(csv.DictReader(Path('history.csv').open())))>0
    ok('validated hot reload, rejected malformed settings and aggregate history')
 finally:
    for p in reversed(children):
        stop_fixture(p)
        if hasattr(p,'terminal'):os.close(p.terminal)
    os.chdir(root)

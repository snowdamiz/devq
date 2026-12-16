"""Real hot reload, restoration and failure handling in a disposable DevQ lab."""
from pathlib import Path
import base64
import os
import subprocess as sp
import sys
import tempfile
import time
sys.dont_write_bytecode = True
root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root))
from tune import apply

lab=root / 'build/devqd-lab'
with tempfile.TemporaryDirectory(prefix='devq-sandbox-') as tmp:
    state=Path(tmp)
    original=sp.check_output([lab, "defaults"])
    policy=state / 'policy'
    ack=state / 'applied'
    base=state / 'policy.automatic'
    policy.write_bytes(original)
    (state / 'meter').write_text("2 0 1 1 0.5")
    def token():
        return base64.b64encode(policy.read_bytes()+b'\0'+(base.read_bytes() if base.exists() else b'')).decode()
    def wait(check):
        end=time.monotonic()+5
        while not check():
            if time.monotonic()>end:
                raise RuntimeError('No acknowledgement from the isolated service')
            time.sleep(.04)
    def reload():
        sp.run([lab,'validate'],check=True,cwd=state)
        (state/'reload').touch()
        wait(lambda:not (state/'reload').exists())
    d=sp.Popen([lab,'serve'],cwd=state)
    try:
        wait(ack.exists)
        first=token()
        custom=[18,29,5,37,300,4.5]
        apply(state,first,'manual',custom,reload)
        assert base.read_bytes()==original and policy.read_bytes()==ack.read_bytes()!=original
        assert ack.read_text().startswith("load 18 29\nswap 5 37\ncache 300\nwake 4.5\n")
        assert ack.read_bytes().splitlines()[4:]==original.splitlines()[4:]
        print('PASS real manual reload, saved automatic settings and unchanged safety parameters')
        for before,nums in [(first,custom),(token(),[44,10,5,37,300,4.5]),(token(),[18,29,5,37,300,float('nan')])]:
            try: apply(state,before,'manual',nums,reload)
            except ValueError: pass
            else: raise AssertionError('unexpected acceptance')
        print('PASS stale edits, reversed ranges and nonfinite values rejected')
        custom[0]=19
        apply(state,token(),'manual',custom,reload)
        assert base.read_bytes()==original and ack.read_text().startswith('load 19 29\n')
        apply(state,token(),'automatic',[],reload)
        assert policy.read_bytes()==ack.read_bytes()==original and not base.exists()
        print('PASS multiple edits then return to exact pre-manual policy')
        def fail():
            if policy.read_bytes()!=original: raise RuntimeError('simulated reload failure')
            reload()
        try: apply(state,token(),'manual',custom,fail)
        except ValueError: pass
        else: raise AssertionError('no failure returned')
        assert policy.read_bytes()==ack.read_bytes()==original and not base.exists()
        print('PASS rollback on failed confirmation')
    finally:
        d.terminate()
        d.wait(timeout=3)

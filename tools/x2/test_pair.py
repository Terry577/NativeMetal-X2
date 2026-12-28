#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Test the shell pipe, not a GPU. Explicit synthetic pixels, ACK and failure propagation."""
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
BUILD = TOOLS.parents[2]/'.build'

# The stand-in is present only in a self-test's temporary directory. The
# script should exit on an error from either half of the pipeline.
SYNTHETIC = r'''#!/usr/bin/env python3
import os, sys
print('SYNTHETIC SOURCE',file=sys.stderr)
for i in range(4):
    rgba = bytes(((31+17*i)%256,(67+29*i)%256,(113+43*i)%256,255))
    if i==1 and os.environ['SCENARIO']=='wrong_pixel':
        rgba = bytes(4)
    sys.stdout.buffer.write(rgba*(64*64))
    sys.stdout.buffer.flush()
    if os.read(0,1)!=b'a':
        sys.exit(12)
    print("ACK",file=sys.stderr)
if os.environ['SCENARIO']=='post_error':
    sys.exit(23)
'''


def main():
    for scenario,code,acks in [('pass',0,4),('wrong_pixel',1,1),('post_error',23,4)]:
        with tempfile.TemporaryDirectory(dir=BUILD) as td:
            base=Path(td)
            shutil.copy2(BUILD/'surface/x2-compare',base/'x2-compare')
            fixture=base/'x2-turnip'
            fixture.write_text(SYNTHETIC)
            fixture.chmod(0o700)
            p=subprocess.run(['/bin/bash','-c','''
                set -euo pipefail
                base="$PWD"
                run="$PWD"
                full=0
                source "$1"
                render turnip 64 64 4 hole rgba immediate
                echo 'RUNNER_FINISHED'
            ''','test',TOOLS/'render-pair.sh'],cwd=base,env=dict(os.environ,SCENARIO=scenario),
                timeout=15,capture_output=True,text=True)
            log=(base/'turnip.log').read_text()
            compare=(base/'turnip.compare.log').read_text()
            if (p.returncode!=code or log.count('ACK')!=acks or
                    ('RUNNER_FINISHED' in p.stdout)!=(code==0) or
                    ('PASS compare' in compare)!=(scenario!='wrong_pixel')):
                raise SystemExit((scenario,p,log,compare))
            print('PASS synthetic pipe',scenario,'rc',code,'acknowledged',acks)


if __name__=='__main__':
    main()

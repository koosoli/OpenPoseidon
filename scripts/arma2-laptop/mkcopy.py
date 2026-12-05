# mkcopy.py <pbo> <entry prefix inside pbo, e.g. MPScenarios\MP_Paradrop.Chernarus> <name> <outdir>
# A test copy of a mission for the original game: unpacked, briefing = 0 appended to its
# description.ext (created if missing), a progress probe appended to init.sqf, packed as
# <outdir>\addons\<name>.pbo with prefix op\missions\<name>.
import os,sys,subprocess
exec(open(os.path.expanduser('~/a2tools/pbox.py')).read().split('d,es=entries')[0])
pbo,pre,name,outdir=sys.argv[1],sys.argv[2].rstrip('\\')+'\\',sys.argv[3],sys.argv[4]
d,es=entries(pbo)
work=os.path.join(outdir,'src',name); os.makedirs(work,exist_ok=True)
n=0; files={}
for nm,m,o,s,off in es:
    if nm.lower().startswith(pre.lower()):
        rel=nm[len(pre):].replace('\\','/'); p=os.path.join(work,rel)
        os.makedirs(os.path.dirname(p) or work,exist_ok=True); open(p,'wb').write(d[off:off+s]); n+=1; files[rel.lower()]=p
desc=files.get('description.ext') or os.path.join(work,'description.ext')
open(desc,'ab').write(b'\n// OPEN POSEIDON TEST COPY: no briefing to click through, as the test harness plays it\nbriefing = 0;\n')
init=files.get('init.sqf') or os.path.join(work,'init.sqf')
probe=os.environ.get('PROBE','[] spawn { while {true} do { diag_log format ["OPPROBE time=%1 player=%2 alive=%3", time, player, alive player]; sleep 5; }; };')
old=open(init,'rb').read() if os.path.exists(init) else b''
# first, so that an init that waits or exits early cannot keep it from running
open(init,'wb').write(b'// OPEN POSEIDON TEST COPY (not the original): probe for the comparison run\ndiag_log "OPSTART";\n'+probe.encode('latin1')+b'\n\n'+old)
os.makedirs(os.path.join(outdir,'addons'),exist_ok=True)
subprocess.run([sys.executable,os.path.expanduser('~/a2tools/pbopack.py'),work,os.path.join(outdir,'addons',name+'.pbo'),'op\\missions\\'+name],check=True)
print(name,n,'files')

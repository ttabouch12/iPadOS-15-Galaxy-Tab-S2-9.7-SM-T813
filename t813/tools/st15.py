import sys,re,pickle,bisect
c=dict(pickle.load(open('/root/ios/names.pkl','rb'))); c.update(pickle.load(open('/root/ios/lsym_qc.pkl','rb'))); cn=sorted(c.items()); k=[x[0] for x in cn]
def nm(m):
    a=int(m[0],16); i=bisect.bisect_right(k,a)-1; return cn[i][1] if i>=0 else m[0]
import subprocess
T={}
for f,p in (('libOSMesa.8.dylib','/root/ios/gl/out/libOSMesa.8.dylib'),('libhakios-gl.dylib','/root/ios/gl/out/libhakios-gl.dylib')):
    T[f]=sorted((int(a[0],16),a[2]) for a in (x.split() for x in subprocess.run(['llvm-nm-20','-n',p],capture_output=True,text=True).stdout.splitlines()) if len(a)==3 and a[1] in 'tT')
def im(m):
    t=T.get(m[1]); 
    if not t: return m[0]
    i=bisect.bisect_right(t,(int(m[2],16),'~'))-1; return 'M:'+t[i][1] if i>=0 else m[0]
for l in open(sys.argv[1],encoding='latin1'):
    if l.startswith('stack15') : print(re.sub(r'0x1[89a-f][0-9a-f]{7,8}',nm,re.sub(r'(lib[\w.-]+)\+([0-9a-f]+)',im,l.strip())).replace(' ','\n   ',) if len(sys.argv)<3 or sys.argv[2] in l else '',end='\n' if len(sys.argv)<3 or sys.argv[2] in l else '')

import subprocess,sys,time,pathlib,ctypes,os
W=pathlib.Path(sys.argv[1]); S=sys.argv[2]; a=sys.argv[3]
exe=str(W/"Llavon Typo/llavon-typo.exe"); pipe="llavon-typo-final"
p=subprocess.Popen([exe,"--pipe",pipe,"--data",str(W/"data")],cwd=str(W/"Llavon Typo"))
log=W/"data/log.txt"; t=time.time()
time.sleep(0.4)
sid=ctypes.c_uint(); ctypes.windll.kernel32.ProcessIdToSessionId(os.getpid(),ctypes.byref(sid))
env=dict(os.environ)
for arch in ("x64","x86"):
    r=subprocess.run([S+f"/build/int-{arch}/bin/frontend-text-service-tests.exe","--companion",rf"\\.\pipe\{pipe}-{sid.value}",rf"\\.\pipe\{pipe}-hint-{sid.value}"],capture_output=True,env=env,timeout=120,cwd=S+f"/build/int-{arch}/frontend")
    print(arch,r.returncode,(r.stdout+r.stderr).decode("utf-8","replace")[-900:])
subprocess.run([exe,"--pipe",pipe,"--quit"],timeout=30); print("ended",p.wait(30)); print(log.read_text(encoding="utf-8"))

"""Measures a street in town on the Vita, quiet and then with shooting, part by part (vita/host/phases.c). Installs build/vita/eboot.bin, which must be
built with P2_PHASES=1; install the usual build afterwards. The player shoots, is hunted by the police and may die; nothing of it is saved.

usage: python tools/vita_busy.py NAME        writes build/console/NAME_log.txt and pictures
"""
import sys,time,subprocess,re,io; sys.path.insert(0,'tools')
import vita_level as v, vita_remote as r, vita_measure as m, difftest as d
name=sys.argv[1]
def install():
    m.keep_autosave(); r.command(v.IP,"quit PSTL00002; wait 4s")
    subprocess.run([sys.executable,"tools/vita_remote.py","update"],check=True)
    m.store("args.txt",b"suburbs-3.fuk -silent")
    f=r.connect(v.IP)
    try: f.delete(r.path(m.DATA+"log.txt"))
    except Exception: pass
    f.quit()
    r.command(v.IP,"screen on; wait 2s; press ps; wait 200ms; release ps; wait 3s; launch PSTL00002"); time.sleep(90)
    v.until(r"LoadMap: suburbs-3[^\0]*\nframe \d+, \d{2,3} ms a frame",300)
    r.command(v.IP,"press ps; wait 300ms; release ps; wait 3s; launch PSTL00002; wait 12s")
    print("runs",flush=True)
    f=r.connect(v.IP); f.delete(r.path(m.DATA+"args.txt")); f.quit()
def log():
    f=r.connect(v.IP); r.get(f,"ux0:data/postal2/log.txt",f"build/console/{name}_log.txt"); f.quit()
if "--running" not in sys.argv: install()
def shot(n): subprocess.run([sys.executable,"tools/vita_remote.py","shot",f"build/console/{name}_{n}.png"])
def crashed():
    log()
    if re.search(r'^(TRAP|FAULT)',open(f'build/console/{name}_log.txt',encoding='latin1').read(),re.M): sys.exit('it crashed')
m.store("go.txt",b"-5775 -11696 -3740 49152 1"); time.sleep(30); shot("A3"); crashed()
m.store("go.txt",b"give Inventory.PistolWeapon"); time.sleep(4)
m.store("go.txt",b"do SwitchWeapon 2"); time.sleep(5); shot("F0")
fire="press r1; wait 150ms; release r1; wait 450ms; "
for k in range(4):
    r.command(v.IP,fire*20+("press right-stick 255 128; wait 700ms; release right-stick; " if k else ""),60); shot(f"F{k+1}"); crashed(); print("fire",k,flush=True)
m.store("go.txt",b"-5775 -11696 -3740 49152 0"); time.sleep(3)
r.command(v.IP,fire*30,60); shot("F5"); crashed()
print("done")

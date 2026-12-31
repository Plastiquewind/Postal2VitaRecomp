"""Compares old and new ways in turns within one scene on the Vita ("do trial 1", vita/host/phases.c): TRIAL lines in build/console/NAME_log.txt.
Installs build/vita/eboot.bin, which must be built with P2_PHASES=1; install the usual build afterwards. The player shoots, is hunted by the police and may die;
nothing of it is saved, but the start writes over the autosave (a copy is kept).

usage: python tools/vita_trial.py NAME [1: strip and calls, 2: scene_walk.c, 3: drawn_objects.c, 4: sound, 5: sounds heard or not, 6: fewer updates of sound, 7: of people, 8: scripts, 29: sound on the fourth core or the third]
       more numbers after the first: each gets its turn in the same places, 24 s each, without the shooting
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
def put(s,w): m.store("go.txt",s.encode()); time.sleep(w)
A="-5775 -11696 -3740"; C="753 -11584 -4420"
several=[w for w in sys.argv[2:] if w.isdigit()]
if len(several)>1:
    for n,p in (("start",None),("A0",A+" 0"),("A3",A+" 49152"),("C0",C+" 0")):
        if p: put(p+" 0",6)
        for t in several: put("do trial "+t,24)
        put("do trial 0",1); shot(n); crashed(); print(n,flush=True)
    print("done"); sys.exit()
put("do trial "+(sys.argv[2] if len(sys.argv)>2 else "1"),20)
for n,p in (("A0",A+" 0"),("A3",A+" 49152"),("C0",C+" 0")):
    put(p+" 0",48); crashed(); print(n,flush=True)
put(f"{A} 49152 0",2); put("give Inventory.PistolWeapon",3); put("do SwitchWeapon 2",4)
fire="press r1; wait 150ms; release r1; wait 450ms; "
for k in range(3): r.command(v.IP,fire*36,60)
shot("F"); crashed(); print("done")

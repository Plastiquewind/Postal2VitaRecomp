"""A fight in the street on the Vita, for the measuring build (P2_PHASES=1): the player cannot be hurt and has shots left ("do fight 1").

usage: python tools/vita_fight.py NAME [--running]     log and pictures: build/console/NAME_*
Each picture stops the game for half a second, in Viewport::Present; leave that out of the results.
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
put("-5775 -11696 -3740 49152 1",26)
put("do fight 1",2); put("give Inventory.PistolWeapon",3); put("do SwitchWeapon 2",4); shot("F0")
fire="press r1; wait 150ms; release r1; wait 450ms; "
for k in range(2):
    r.command(v.IP,fire*30+"press right-stick 255 128; wait 500ms; release right-stick; ",60); shot(f"F{k+1}"); crashed(); print("fire",k,flush=True)
time.sleep(20); shot("after"); crashed(); print("done")

"""SO3 game-tester tour: for every community save (one-save memory cards in $SO3_SAVES_DIR/cards, default
games/so3/saves_online/cards; results.json there lists each card's key, location ("where") and story counter), boot headless, load the save,
walk around / press confirm for a while. Purpose:
  1. harvest - record every vector-unit program and translate every code window the build does not have yet (so they can be baked
     into the static build and no player gets a first-visit pause);
  2. find crashes / halts ("missing code", errors) in areas nobody tested;
  3. leave a save state per area (games/so3/tour/<name>.state) for windowed speed runs, and a contact sheet per area for visual review.

    python scripts/so3_tour.py [--jobs 3] [--only substring] [--walk 7200]
Result: games/so3/tour/report.json (+ <name>.log, <name>.state, <name>_sheet.jpg)
"""
import argparse, glob, json, os, re, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
R = str(__import__("pathlib").Path(__file__).resolve().parents[1]).replace("\\", "/")
G = os.environ.get("SO3_GAME_DIR", R + "/games/so3").replace("\\", "/")
S = os.environ.get("SO3_SAVES_DIR", G + "/saves_online").replace("\\", "/"); T = G + "/tour"
ap = argparse.ArgumentParser(); ap.add_argument("--jobs", type=int, default=3); ap.add_argument("--only", default=""); ap.add_argument("--walk", type=int, default=7200); ap.add_argument("--flip", default=""); ap.add_argument("--redo", action="store_true"); ap.add_argument("--names", default=""); ap.add_argument("--timeout", type=int, default=2400)
a = ap.parse_args()
os.makedirs(T, exist_ok=True)
FLIP = set(x for x in a.flip.split(",") if x)
res = json.load(open(S + "/results.json", encoding="utf-8"))
DISC2 = re.compile(r"Diplo|Arena|Aquaelie|Gemity|Sphere|Spiral|Firewall|Urssa|Maze|Styx|Moonbase|Arkives|Lost City|Surferio Ruins", re.I)
fw = lambda s: s.replace("\u3000", " ").translate({i: i - 0xFEE0 for i in range(0xFF01, 0xFF5F)})

jobs = []
for key, r in res.items():
    if r.get("skip"): continue
    name = re.sub(r"[^A-Za-z0-9]+", "_", key)[-60:]
    card = f"{S}/cards/{name}.ps2"
    if not os.path.exists(card) or (a.only and a.only.lower() not in (name + fw(r.get("where", ""))).lower()): continue
    if a.names and not any(name.startswith(n) or name.endswith(n) for n in a.names.split(",")): continue
    jobs.append((name, card, fw(r.get("where", "")), r))

def one(job):
    name, card0, where, r = job
    card = f"{T}/{name}.ps2"; shutil.copy(card0, card)
    d2 = bool(DISC2.search(where)) != (name in FLIP)   # --flip NAME: the other disc (post-game saves sit in disc-1 towns on either disc)
    boot, other = ("disc2.iso", "disc.iso") if d2 else ("disc.iso", "disc2.iso")
    t = 1620
    presses = ["600:start", "900:cross", "1080:cross", f"{t}:cross", f"{t+60}:left", f"{t+120}:cross", "2300:cross", "2400:left", "2440:up", "2500:cross"]   # dismiss "Load Successful"; "No Battle Trophies data, continue?" has the cursor on No -> up = Yes
    f0 = 3400
    dirs = ["right", "up", "left", "down", "right", "down", "left", "up"]
    f = f0; k = 0
    while f < f0 + a.walk:
        presses.append(f"{f}:{dirs[k % 8]}:200"); k += 1
        if k % 3 == 0: presses.append(f"{f+205}:cross")
        f += 220
    end = f0 + a.walk
    fr = f"{T}/{name}_frames"; shutil.rmtree(fr, ignore_errors=True); os.makedirs(fr)
    env = dict(os.environ, PS2_EE_LIVE="1", PS2_VU_RECORD=G + "/vu1", PS2_VU0_RECORD=G + "/vu0")
    cmd = [R + "/build/native-so3/ps2run.exe", "--disc", f"{G}/{boot}", "--disc2", f"{G}/{other}", "--game-dir", G, "--memcard", card,
           "--rtc", "1100000000", "--frames", str(end), "--no-record", "--frames-dir", fr, "--frame-every", "450",
           "--save-state", f"{f0}:{T}/{name}.state"]
    for p in presses: cmd += ["--press", p]
    t0 = time.time()
    with open(f"{T}/{name}.log", "w", encoding="utf-8") as lf:   # straight to the file: a killed run keeps its log
        try:
            code = subprocess.run(cmd, cwd=R, env=env, stdout=lf, stderr=subprocess.STDOUT, timeout=a.timeout, creationflags=0x4000).returncode
        except subprocess.TimeoutExpired:
            code = "timeout"
    out = open(f"{T}/{name}.log", encoding="utf-8", errors="replace").read()
    flags = {k: out.count(k) for k in ("missing code", "halt", "[crash]", "unknown opcode", "not implemented", "unimplemented", "assert", "sync-wait")}
    stopped = next((l for l in out.splitlines()[::-1] if l.startswith("[ee] stopped")), "")
    sheet = None
    try:
        from PIL import Image
        fs = sorted(glob.glob(fr + "/*.ppm"))[-16:]
        if fs:
            ims = [Image.open(x).convert("RGB").resize((320, 224)) for x in fs]
            s = Image.new("RGB", (4 * 320, ((len(ims) + 3) // 4) * 224))
            for i, im in enumerate(ims): s.paste(im, ((i % 4) * 320, (i // 4) * 224))
            sheet = f"{T}/{name}_sheet.jpg"; s.save(sheet, quality=85)
    except Exception as e:
        sheet = f"sheet failed: {e}"
    shutil.rmtree(fr, ignore_errors=True)
    return dict(name=name, where=where, disc=2 if d2 else 1, exit=code, wall_s=round(time.time() - t0), flags=flags, stopped=stopped[:160],
                state=os.path.exists(f"{T}/{name}.state"), sheet=sheet)

n_vu = lambda: (len(glob.glob(G + "/vu1/*.bin")), len(glob.glob(G + "/vu0/*.bin")), len(glob.glob(G + "/ee-live/*")))
_rep0 = json.load(open(T + "/report.json")) if os.path.exists(T + "/report.json") else {}
if not a.redo: jobs = [j for j in jobs if not (j[0] in _rep0 and _rep0[j[0]].get("state") and j[0] not in FLIP)]
before = n_vu(); print("tour of", len(jobs), "saves; vu1/vu0/ee-live before:", before, flush=True)
rep = json.load(open(T + "/report.json")) if os.path.exists(T + "/report.json") else {}
with ThreadPoolExecutor(a.jobs) as ex:
    for r in ex.map(one, jobs):
        rep[r["name"]] = r; json.dump(rep, open(T + "/report.json", "w"), indent=1)
        print(f"{r['name'][:38]:38} {r['where'][:22]:22} d{r['disc']} exit={r['exit']} {r['wall_s']}s state={r['state']} {[k for k, v in r['flags'].items() if v]} | {r['stopped'][:70]}", flush=True)
print("vu1/vu0/ee-live after:", n_vu(), "before:", before)

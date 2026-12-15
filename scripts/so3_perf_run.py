"""SO3 performance run (game folder: games/so3, or SO3_GAME_DIR): play one scripted scenario in the real window (the player's MAX GRAPHICS settings), log every frame, summarise.

    python scripts/so3_perf_run.py NAME --state save4_loaded.state --frames 12600 --presses-file right_presses.txt [--scale 4] [--env K=V]...
    python scripts/so3_perf_run.py NAME --boot --frames 5600 --presses-file right_presses.txt        # from power-on
    python scripts/so3_perf_run.py NAME --card SO3_saves_card3.ps2 ...                                # another memory card (copied first)

Out: games/so3/perf/NAME.framelog (one line per emulated frame), NAME.log (runner log), NAME.json (summary), and it prints the summary.
Sound: muted on the Windows side by scripts/mute_guard.py (run it in the background); the game still makes its sound internally.
"""
import argparse, json, os, shutil, statistics, subprocess, sys, time
R = str(__import__("pathlib").Path(__file__).resolve().parents[1]).replace("\\", "/")
G = os.environ.get("SO3_GAME_DIR", R + "/games/so3").replace("\\", "/")
OUT = G + "/perf"
ap = argparse.ArgumentParser()
ap.add_argument("name"); ap.add_argument("--state"); ap.add_argument("--boot", action="store_true")
ap.add_argument("--frames", type=int, required=True); ap.add_argument("--presses-file"); ap.add_argument("--press", action="append", default=[])
ap.add_argument("--scale", default="4"); ap.add_argument("--backend", default="vulkan"); ap.add_argument("--card", default=G + "/pcsx2-copy.ps2")
ap.add_argument("--env", action="append", default=[]); ap.add_argument("--exe", default=R + "/build/native-so3/ps2run.exe")
ap.add_argument("--no-hd", action="store_true"); ap.add_argument("--show", action="store_true", help="real fullscreen window instead of the hidden one"); ap.add_argument("--timeout", type=int, default=1500)
ap.add_argument("--shots", default="", help="comma list of emulated frames to screenshot the window at (approximate, by frame log)")
ap.add_argument("--save-state", action="append", default=[]); ap.add_argument("--from-frame", type=int, default=0)
a = ap.parse_args()
os.makedirs(OUT, exist_ok=True)
flog = f"{OUT}/{a.name}.framelog"
for f in (flog,):
    if os.path.exists(f): os.remove(f)
env = dict(os.environ, PS2_EE_LIVE="1", PS2_GPU_BACKEND=a.backend, PS2_SCALE=a.scale, PS2_SHARPEN="0.6", PS2_ANISO="16", PS2_SHARP_2D="2",
           PS2_LOOK="sharp", PS2_DEINTERLACE="mad", PS2_FRAME_LOG=flog, PS2_PRESENT_LOG="1",
           # the launcher's speed switches (AGENTS.md section 3): without them a walk drops to 12-34 fps (WORKLIST P-02)
           PS2_GPU_SUBMIT_THREAD="1", PS2_TILE_THREAD="1", PS2_TILE="16", PS2_DEPTH_TRIP="1", PS2_EE_LIVE_OPT="-O1")
if not a.no_hd:
    env.update(PS2_FIS_HD=G + "/fis-hd", PS2_EXTRA_HD=G + "/extra-hd", PS2_TEX_OVERRIDES=G + "/ui-pack", PS2_TEX_OVERRIDE_ALL="1", PS2_HD_FONT=G + "/font-hd")
for kv in a.env:
    k, v = kv.split("=", 1); env[k] = v
card = G + "/perf-card.ps2"; shutil.copy(a.card, card)
presses = list(a.press)
if a.presses_file:
    toks = open(a.presses_file if os.path.isabs(a.presses_file) else G + "/" + a.presses_file).read().split()
    presses += [toks[i + 1] for i in range(0, len(toks) - 1, 2) if toks[i] == "--press"]
presses = [p for p in presses if int(p.split(":")[0]) >= a.from_frame]
cmd = [a.exe, "--disc", G + "/disc.iso", "--disc2", G + "/disc2.iso", "--game-dir", G, "--memcard", card, "--rtc", "1100000000", "--no-record",
       "--window", "--widescreen", "--frames", str(a.frames)]
if a.show: cmd.append("--fullscreen")
else: env["PS2_WINDOW_HIDDEN"] = "1"   # default: nothing on the screen
if a.state and not a.boot:
    cmd += ["--load-state", a.state if os.path.isabs(a.state) else G + "/" + a.state]
for s in a.save_state: cmd += ["--save-state", s]
for p in presses: cmd += ["--press", p]
t0 = time.time()
with open(f"{OUT}/{a.name}.log", "w") as log:
    p = subprocess.Popen(cmd, cwd=R, env=env, stdout=log, stderr=subprocess.STDOUT)
    shots = sorted(int(x) for x in a.shots.split(",") if x)
    try:
        while p.poll() is None:
            if time.time() - t0 > a.timeout: p.kill(); print("TIMEOUT - killed"); break
            if shots and os.path.exists(flog):
                try:
                    with open(flog, "rb") as f:
                        f.seek(max(0, os.path.getsize(flog) - 200)); last = f.read().decode(errors="ignore").strip().splitlines()[-1].split()
                    if last and last[0].isdigit() and int(last[0]) >= shots[0]:
                        from PIL import ImageGrab
                        ImageGrab.grab().save(f"{OUT}/{a.name}_f{shots.pop(0)}.png")
                except Exception: pass
            time.sleep(0.2)
    finally:
        if p.poll() is None: p.kill()
wall = time.time() - t0
rows = []
if os.path.exists(flog):
    for ln in open(flog).read().splitlines()[1:]:
        t = ln.split()
        if len(t) >= 8: rows.append([float(x) for x in t[:8]])
log_txt = open(f"{OUT}/{a.name}.log", errors="replace").read()
S = {"name": a.name, "exit": p.returncode, "wall_s": round(wall, 1), "frames_logged": len(rows), "scale": a.scale, "backend": a.backend}
if rows:
    skip = 120  # first 2 s after load: state restore / window creation
    rr = rows[skip:] if len(rows) > skip * 2 else rows
    ms = [r[1] for r in rr]; srt = sorted(ms)
    S.update(first_frame=int(rr[0][0]), last_frame=int(rr[-1][0]),
             avg_fps=round(1000 * len(ms) / sum(ms), 2), median_ms=round(statistics.median(ms), 2),
             p99_ms=round(srt[int(len(srt) * 0.99)], 2), p999_ms=round(srt[min(len(srt) - 1, int(len(srt) * 0.999))], 2), max_ms=round(srt[-1], 1),
             over_20ms=sum(m > 20 for m in ms), over_33ms=sum(m > 33.4 for m in ms), over_50ms=sum(m > 50 for m in ms), over_100ms=sum(m > 100 for m in ms),
             cpu_ms_avg=round(statistics.mean(r[2] for r in rr), 2), wait_window_ms_avg=round(statistics.mean(r[3] for r in rr), 2),
             wait_sound_ms_avg=round(statistics.mean(r[4] for r in rr), 2), interpreted_vu=int(sum(r[6] for r in rr)),
             shapes_avg=int(statistics.mean(r[5] for r in rr)))
    # per-second fps: worst 10 one-second windows
    sec, acc, n, f0 = [], 0.0, 0, rr[0][0]
    for r in rr:
        acc += r[1]; n += 1
        if acc >= 1000: sec.append((round(1000 * n / acc, 1), int(f0), int(r[0]))); acc, n, f0 = 0.0, 0, r[0]
    S["seconds"] = len(sec); S["seconds_below_58"] = sum(s[0] < 58 for s in sec); S["seconds_below_50"] = sum(s[0] < 50 for s in sec)
    S["worst_seconds"] = sorted(sec)[:10]
    S["worst_frames"] = [dict(frame=int(r[0]), ms=round(r[1], 1), cpu_ms=round(r[2], 1), wait_win=round(r[3], 1), shapes=int(r[5]), interp=int(r[6]))
                         for r in sorted(rr, key=lambda r: -r[1])[:15]]
S["log_flags"] = {k: log_txt.count(k) for k in ("missing code", "[ee-live] compiled", "[ee-live]", "[vu-live]", "error", "Error", "fatal", "sync-wait", "[crash]")}
S["gpu_line"] = next((l for l in log_txt.splitlines() if l.startswith("[gpu]")), "")
S["tail"] = log_txt.strip().splitlines()[-3:]
json.dump(S, open(f"{OUT}/{a.name}.json", "w"), indent=1)
print(json.dumps(S, indent=1))

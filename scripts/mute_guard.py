"""Keep ps2run.exe silent on the Windows side (per-app mute in the volume mixer), nothing else is touched.
The game still produces its sound internally; only this app's output to the speakers is muted.
Run in the background while testing:  python mute_guard.py [seconds]   (default: until killed)
Windows remembers the per-app mute for this exe path, so later launches start muted too."""
import sys, time
from pycaw.pycaw import AudioUtilities

NAMES = {"ps2run.exe"}
end = time.time() + float(sys.argv[1]) if len(sys.argv) > 1 else None
seen = set()
while end is None or time.time() < end:
    try:
        for s in AudioUtilities.GetAllSessions():
            p = s.Process
            if p is None or p.name().lower() not in NAMES:
                continue
            v = s.SimpleAudioVolume
            if not v.GetMute():
                v.SetMute(1, None)
            if p.pid not in seen:
                seen.add(p.pid)
                print(f"[mute] ps2run.exe pid {p.pid} muted in the Windows mixer", flush=True)
    except Exception as e:  # device change etc.
        print("[mute] retry:", e, flush=True)
    time.sleep(0.05)

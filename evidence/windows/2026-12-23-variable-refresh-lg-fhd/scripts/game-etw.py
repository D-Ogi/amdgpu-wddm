"""Does the monitor follow a game? Reads the blanks and the flips of a DxgKrnl trace (text dump of xperf, or the zip of it).

usage: game-etw.py <dump or zip> [<raw csv to write> [<name in the zip>]]
       game-etw.py <raw csv>       counts the same numbers again from a file that this program wrote

A blank is an event VSyncDPCMultiPlane, a flip an event MMIOFlipMultiPlaneOverlay3. For each flip interval the program says
if it lies in the range of the monitor (48 to 100 Hz), and how far the blank interval next to it is from it. With a fixed
refresh rate the blank intervals are all the same; with a variable one they are the flip intervals."""
import io
import re
import statistics
import sys
import zipfile
from bisect import bisect_right
from collections import Counter


def lines(path):
    if path.endswith(".zip"):
        z = zipfile.ZipFile(path)
        name = sys.argv[3] if len(sys.argv) > 3 else z.namelist()[0]
        return io.TextIOWrapper(z.open(name), encoding="utf-8", errors="replace")
    return open(path, encoding="utf-8", errors="replace")


heads, blanks, flips, kinds = {}, [], [], Counter()
inside = False
raw = sys.argv[1].endswith(".csv")
if raw:
    for line in list(lines(sys.argv[1]))[1:]:
        kind, ms, given, result, duration = line.rstrip("\n").split(",")
        kinds[kind] += 1
        if kind == "blank":
            blanks.append(float(ms))
        else:
            flips.append((float(ms), given, result, duration))
for line in [] if raw else lines(sys.argv[1]):
    if line.startswith("BeginHeader"):
        inside = True
        continue
    if line.startswith("EndHeader"):
        inside = False
        continue
    cells = [c.strip() for c in line.rstrip("\n").split(",")]
    name = cells[0].replace("Microsoft-Windows-DxgKrnl/", "").split("/")[0]
    if inside:
        heads[name] = cells
        continue
    kinds[name] += 1
    ms = int(cells[1]) / 1000.0
    if name == "VSyncDPCMultiPlane":
        blanks.append(ms)
    elif name == "MMIOFlipMultiPlaneOverlay3":
        head = heads[name]
        # arrays (PresentId[PlaneCount], LayerIndex[PlaneCount]) have one element with one plane, so the columns match
        row = dict(zip(head, cells))
        flips.append((ms, row.get("InputFlags", "?"), row.get("OutputFlags", "?"), row.get("Duration", "?")))
print("events:", ", ".join(f"{k} {n}" for k, n in kinds.most_common(8)))
if len(blanks) < 3 or len(flips) < 3:
    sys.exit("not enough blanks or flips")
print("flip kinds (InputFlags, OutputFlags, Duration):", Counter(f[1:] for f in flips).most_common(6))
if len(sys.argv) > 2:
    with open(sys.argv[2], "w", encoding="ascii", newline="\n") as f:
        f.write("kind,ms,input,output,duration\n")
        for ms, kind in sorted([(b, None) for b in blanks] + [(x[0], x) for x in flips], key=lambda e: e[0]):
            f.write(f"blank,{ms:.3f},,,\n" if kind is None else f"flip,{ms:.3f},{kind[1]},{kind[2]},{kind[3]}\n")
times = [f[0] for f in flips]
span = (times[-1] - times[0]) / 1000.0
inner = [b for b in blanks if times[0] <= b <= times[-1]]
df = [b - a for a, b in zip(times, times[1:])]
db = [b - a for a, b in zip(inner, inner[1:])]


def text(v):
    s = sorted(v)
    return (f"mean {statistics.mean(v):6.3f} sd {statistics.pstdev(v):6.3f} | 1% {s[len(s) // 100]:6.3f} median {s[len(s) // 2]:6.3f}"
            f" 99% {s[-1 - len(s) // 100]:6.3f} | min {s[0]:6.3f} max {s[-1]:6.3f} ms")


print(f"{span:.2f} s: {len(df) / span:6.2f} flips/s, {len(db) / span:6.2f} blanks/s")
print("flip intervals ", text(df))
print("blank intervals", text(db))
low, high = 10.0, 1000.0 / 48
within = [d for d in df if low <= d <= high]
print(f"flip intervals in 10.0 to 20.8 ms: {len(within)} of {len(df)}, shorter {sum(d < low for d in df)}, longer {sum(d > high for d in df)}")
# For each flip interval in the range: how many blanks ended in it, and the interval of the blank after the second flip.
one, near = 0, 0
for a, b in zip(times, times[1:]):
    if not low <= b - a <= high:
        continue
    n = bisect_right(blanks, b) - bisect_right(blanks, a)
    one += n == 1
    i = bisect_right(blanks, b)
    if 0 < i < len(blanks) and abs((blanks[i] - blanks[i - 1]) - (b - a)) < 1.0:
        near += 1
if within:
    print(f"of these, exactly one blank between the two flips: {one} ({100 * one / len(within):.1f} %)")
    print(f"of these, the blank interval is the flip interval within 1 ms: {near} ({100 * near / len(within):.1f} %)")
hist = Counter(round(d) for d in db)
print("blank intervals by ms:", " ".join(f"{k}:{hist[k]}" for k in sorted(hist)))

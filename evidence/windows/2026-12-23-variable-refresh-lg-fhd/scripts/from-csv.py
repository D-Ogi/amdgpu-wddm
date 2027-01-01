"""Counts the refresh of a vrrtest run from its raw times (kind,ms), without the statistics of the program itself.

usage: from-csv.py <seconds of one step> <file.csv> ...
For each step: the frames, the vertical blanks, and the median distance between two of each. The first half second of a
step is left out, as in the program."""
import statistics
import sys


def main():
    seconds = float(sys.argv[1])
    for name in sys.argv[2:]:
        blanks, presents = [], []
        for line in open(name, encoding="ascii").read().splitlines()[1:]:
            kind, ms = line.split(",")
            (blanks if kind == "blank" else presents).append(float(ms))
        start = 0.0
        print(name.replace("\\", "/").rsplit("/", 1)[-1], len(presents), "frames,", len(blanks), "blanks")
        while start + seconds * 1000 <= presents[-1] + 100:
            low, high = start + 500, start + seconds * 1000
            f = [t for t in presents if low <= t < high]
            b = [t for t in blanks if low <= t < high]
            df = [y - x for x, y in zip(f, f[1:])]
            db = [y - x for x, y in zip(b, b[1:])]
            print(f"  {start / 1000:4.0f} s: {len(f):4d} frames {len(b):4d} blanks | frame {statistics.median(df):7.3f} ms"
                  f" | blank {statistics.median(db):7.3f} ms, {min(db):7.3f} to {max(db):7.3f}")
            start += seconds * 1000


main()

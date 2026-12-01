"""Run the native benchmark and plot paired lookup measurements."""
import argparse
import csv
from collections import defaultdict
from io import StringIO
import os
from pathlib import Path
import shutil
from statistics import median
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SIZES = (1_000, 10_000, 100_000)
METRICS = ("us_per_lookup", "comparisons_per_lookup", "page_visits_per_lookup")


def write_csv(path, rows):
    with path.open("w", newline="", encoding="ascii") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def summarize(raw):
    groups = defaultdict(list)
    for row in raw:
        groups[int(row["rows"]), row["outcome"], row["method"]].append(row)
    summary = []
    for size in SIZES:
        for outcome in ("hit", "miss"):
            for method in ("scan", "index"):
                runs = groups[size, outcome, method]
                if len(runs) != 5 or {int(r["round"]) for r in runs} != set(range(1, 6)):
                    raise ValueError("incomplete benchmark repetitions")
                result = {"rows": size, "outcome": outcome, "method": method}
                for metric in METRICS:
                    result[metric] = round(median(float(r[metric]) for r in runs), 6)
                summary.append(result)
    return summary


def plot(summary, outdir):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.ticker import FixedLocator, FixedFormatter, LogLocator, NullFormatter

    colors = {"scan": "#ab4e12", "index": "#106679"}
    charts = [
        ("us_per_lookup", "Lookup time", "Microseconds per lookup", "lookup-time.png"),
        ("page_visits_per_lookup", "Logical page visits", "Page visits per lookup", "page-visits.png"),
    ]
    for metric, title, unit, name in charts:
        fig, axes = plt.subplots(1, 2, figsize=(9, 4.7), sharey=True, layout="constrained")
        for ax, outcome, caption in zip(axes, ("hit", "miss"), ("Present ID", "Missing ID")):
            for method, marker in (("scan", "o"), ("index", "s")):
                series = [r[metric] for r in summary if r["outcome"] == outcome and r["method"] == method]
                label = "Sequential scan" if method == "scan" else "B+ tree"
                ax.plot(SIZES, series, marker=marker, lw=2.1, ms=6, color=colors[method], label=label)
            ax.set(xscale="log", yscale="log", title=caption, xlabel="Records in table")
            ax.xaxis.set_major_locator(FixedLocator(SIZES))
            ax.xaxis.set_major_formatter(FixedFormatter(["1,000", "10,000", "100,000"]))
            ax.xaxis.set_minor_formatter(NullFormatter())
            ax.yaxis.set_major_locator(LogLocator(base=10, numticks=8))
            ax.grid(axis="y", which="major", color="#d5dce0", linewidth=.7)
            ax.spines[["right", "top"]].set_visible(False)
            ax.tick_params(labelsize=9)
            ax.margins(x=.12, y=.18)
        axes[0].set_ylabel(unit + " (log scale)")
        axes[0].legend(frameon=False, fontsize=9)
        fig.suptitle(title + " by table size", fontsize=16, weight="bold")
        fig.savefig(outdir / name, dpi=165, facecolor="white")
        plt.close(fig)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, default=ROOT / "results")
    p.add_argument("--keep-largest", type=Path, help="keep the 100,000-row database at a new path")
    p.add_argument("--csv-only", action="store_true", help="skip plotting; requires only Python's standard library")
    args = p.parse_args()
    if args.keep_largest and args.keep_largest.exists():
        p.error("the destination database already exists")
    if not args.csv_only:
        try:
            import matplotlib  # noqa: F401
        except ImportError:
            p.error("install benchmark/requirements.txt, or use --csv-only")
    exe = ROOT / ("minidb-bench.exe" if os.name == "nt" else "minidb-bench")
    raw = []
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        for size in SIZES:
            print(f"Benchmarking {size:,} rows...", flush=True)
            db = Path(tmp) / f"students-{size}.db"
            result = subprocess.run([exe, db, str(size)], text=True, stdout=subprocess.PIPE, check=True)
            raw.extend(csv.DictReader(StringIO(result.stdout)))
        summary = summarize(raw)
        if args.keep_largest:
            args.keep_largest.parent.mkdir(parents=True, exist_ok=True)
            with db.open("rb") as source, args.keep_largest.open("xb") as dest:
                shutil.copyfileobj(source, dest)
    write_csv(args.out / "runs.csv", raw)
    write_csv(args.out / "summary.csv", summary)
    if not args.csv_only:
        plot(summary, args.out)
    print(f"Results in {args.out}")


if __name__ == "__main__":
    main()


#!/usr/bin/env python3
import argparse
import csv
import statistics
import subprocess
import sys
from pathlib import Path


def load_latencies(csv_path: str) -> list[tuple[int, float]]:
    with open(csv_path, newline="") as f:
        return [(int(row["cycle"]), float(row["latency_us"])) for row in csv.DictReader(f)]


def percentile(sorted_data: list[float], p: float) -> float:
    idx = min(len(sorted_data) - 1, int(p * (len(sorted_data) - 1)))
    return sorted_data[idx]


def print_ascii_histogram(data: list[float], bins: int = 15, width: int = 40):
    lo, hi = min(data), max(data)
    if lo == hi:
        hi = lo + 1.0
    step = (hi - lo) / bins
    counts = [0] * bins
    for x in data:
        idx = min(bins - 1, int((x - lo) / step))
        counts[idx] += 1
    peak = max(counts) or 1
    for i, c in enumerate(counts):
        a = lo + i * step
        b = a + step
        bar = "#" * int(round(c / peak * width))
        print(f"  {a:7.1f} - {b:7.1f} us | {bar:<{width}} ({c})")


def save_png_plot(
    rows: list[tuple[int, float]],
    out_png: str,
    limit_us: float = 200.0,
    size_bytes: int | None = None,
):
    try:
        import matplotlib.pyplot as plt
    except ImportError:
        print("  [info] matplotlib не установлен — PNG-график пропущен")
        return

    cycles = [c for c, _ in rows]
    values = [v for _, v in rows]

    ok_x = [c for c, v in rows if v <= limit_us]
    ok_y = [v for _, v in rows if v <= limit_us]
    over_x = [c for c, v in rows if v > limit_us]
    over_y = [v for _, v in rows if v > limit_us]

    fig, ax = plt.subplots(figsize=(12, 5))

    if ok_x:
        ax.vlines(ok_x, 0, ok_y, colors="#4c72b0", linewidth=0.8, alpha=0.9)

    ax.vlines(
        over_x,
        0,
        over_y,
        colors="#c44e52",
        linewidth=1.1,
        label=f"Выше {limit_us:.0f} мкс ({len(over_x)} циклов)",
        zorder=3,
    )
    ax.axhline(
        limit_us,
        color="#c44e52",
        linestyle="--",
        linewidth=1.5,
        label=f"Уровень {limit_us:.0f} мкс",
        zorder=4,
    )

    start_cycle = cycles[0]
    title = f"Время выполнения по циклам)"
    if size_bytes is not None:
        title += f" [{size_bytes} Б]"

    ax.set_title(title)
    ax.set_xlabel("Номер цикла")
    ax.set_ylabel("Время (мкс)")
    ax.set_xlim(start_cycle, cycles[-1])
    ax.set_ylim(0, max(max(values), limit_us) * 1.05)
    ax.grid(axis="y", linestyle=":", alpha=0.6)
    ax.legend(loc="upper right")

    fig.tight_layout()
    fig.savefig(out_png, dpi=150)
    plt.close(fig)
    print(f"  [saved] {out_png}")


def report(
    csv_path: str,
    size_bytes: int | None = None,
    png_path: str | None = None,
    limit_us: float = 200.0,
):
    rows = load_latencies(csv_path)
    s = sorted(v for _, v in rows)

    p50, p95, p99 = percentile(s, 0.50), percentile(s, 0.95), percentile(s, 0.99)
    over_cnt = sum(1 for v in s if v > limit_us)

    print(f"\nОтчет: {csv_path}")
    print(
        f"  min={s[0]:.1f} us | mean={statistics.mean(s):.1f} us | "
        f"p50={p50:.1f} us | p95={p95:.1f} us | p99={p99:.1f} us | max={s[-1]:.1f} us"
    )
    print(f"  Выше {limit_us:.0f} мкс: {over_cnt} из {len(s)} циклов")

    if size_bytes == 2048:
        status = "PASS" if p99 <= limit_us else "FAIL"
        print(f"  Проверка 2 КБ <= {limit_us:.0f} мкс (p99): [{status}]")

    print_ascii_histogram(s)
    if png_path:
        save_png_plot(rows, png_path, limit_us=limit_us, size_bytes=size_bytes)


def run_local_suite(binary: str, nodes: int, cycles: int, sizes: list[int], limit_us: float):
    for sz in sizes:
        procs = []
        csv_master = f"bench_{nodes}n_{sz}b.csv"
        for nid in range(nodes):
            out = csv_master if nid == 0 else f"/tmp/mcast_node_{nid}.csv"
            cmd = [
                binary, "--id", str(nid), "--nodes", str(nodes),
                "--size", str(sz), "--cycles", str(cycles),
                "--iface", "127.0.0.1", "--loopback", "--out", out,
            ]
            procs.append(subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True))

        for p in procs:
            _, err = p.communicate()
            if p.returncode != 0:
                print(f"Ошибка узла: {err}", file=sys.stderr)
                sys.exit(1)

        report(csv_master, size_bytes=sz, png_path=f"plot_{nodes}n_{sz}b.png", limit_us=limit_us)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description="Бенчмарк и графики по циклам для mcast_node")
    ap.add_argument("--local", action="store_true", help="Локальный запуск через loopback")
    ap.add_argument("--bin", default="./mcast_node", help="Путь к бинарнику")
    ap.add_argument("--nodes", type=int, default=2, help="Количество узлов (2..10)")
    ap.add_argument("--cycles", type=int, default=2000, help="Количество циклов")
    ap.add_argument("--sizes", nargs="+", type=int, default=[1024, 2048, 16384, 102400], help="Размеры в байтах")
    ap.add_argument("--analyze", help="Анализ готового CSV с реального кластера")
    ap.add_argument("--size-hint", type=int, help="Размер данных в байтах для --analyze")
    ap.add_argument("--limit", type=float, default=200.0, help="Пороговый уровень в мкс (по умолчанию 200)")
    args = ap.parse_args()

    if args.analyze:
        report(
            args.analyze,
            size_bytes=args.size_hint,
            png_path=Path(args.analyze).with_suffix(".png").name,
            limit_us=args.limit,
        )
    elif args.local:
        run_local_suite(args.bin, args.nodes, args.cycles, args.sizes, args.limit)
    else:
        ap.print_help()
#!/usr/bin/env python3
"""Show report: combine BoothCounter CSV exports with your sales export.

Reads both the ESP32 Bluetooth counter CSV and the Android camera app CSV.

Usage:
  python tools/show_report.py booth-counts.csv
  python tools/show_report.py booth-counts.csv --sales square-transactions.csv
  python tools/show_report.py booth-counts.csv --sales paypal.csv --people-per-stop 1.4 --out report.md

Works with Square and PayPal exports, or any CSV that has a date, a time and an
amount column (e.g. a simple sheet with columns: date,time,amount).
Standard library only; no installs needed.
"""

import argparse
import csv
import re
import sys
from collections import defaultdict
from datetime import datetime, timedelta

DATE_FORMATS = ["%Y-%m-%d", "%m/%d/%Y", "%m/%d/%y", "%d.%m.%Y", "%b %d, %Y", "%d %b %Y"]
TIME_FORMATS = ["%H:%M:%S", "%H:%M", "%I:%M:%S %p", "%I:%M %p", "%I:%M:%S%p", "%I:%M%p"]
AMOUNT_COLUMNS = ["gross sales", "gross", "total collected", "amount", "total", "net sales", "sale", "price"]


# ---------------------------------------------------------------- counter data
def load_counter(paths, mode):
    near_col = "phones_near" if mode == "phones" else "devices_near"
    stop_col = "stops_phones" if mode == "phones" else "stops_all"
    rows = []
    for p in paths:
        with open(p, newline="", encoding="utf-8-sig") as f:
            for r in csv.DictReader(f):
                try:
                    t = datetime.strptime(r["local_time"], "%Y-%m-%d %H:%M") if r.get("local_time") else None
                    if "passersby" in r:  # camera app CSV: counts people directly
                        rows.append({
                            "src": "camera",
                            "boot": int(r["session"]),
                            "time": t,
                            "show": (r.get("show") or "").strip(),
                            "near": int(r.get("passersby") or 0),
                            "passed": int(r.get("passersby") or 0),
                            "stops": int(r.get("stops") or 0),
                        })
                        continue
                    rows.append({
                        "src": "bluetooth",
                        "passed": 0,
                        "boot": int(r["boot"]),
                        "time": t,
                        "show": (r.get("show") or "").strip(),
                        "near": int(r.get(near_col) or 0),
                        "stops": int(r.get(stop_col) or 0),
                    })
                except (KeyError, ValueError):
                    continue
    return rows


def group_shows(rows):
    """One group per show name per day per counter type. Power cuts during a
    show (same name, same day) are merged. Unnamed sessions are reported on
    their own."""
    groups = defaultdict(list)
    for r in rows:
        day = r["time"].date().isoformat() if r["time"] else "time not set"
        cam = r["src"] == "camera"
        label = r["show"] or (f"Camera session #{r['boot']}" if cam else f"Power-up #{r['boot']}")
        groups[(label, day, r["src"])].append(r)
    return groups


# ---------------------------------------------------------------- sales data
def parse_amount(s):
    s = (s or "").strip()
    neg = s.startswith("(") and s.endswith(")") or s.startswith("-")
    s = re.sub(r"[^0-9.]", "", s.replace(",", ""))
    if not s:
        return None
    v = float(s)
    return -v if neg else v


def parse_dt(date_s, time_s):
    date_s, time_s = (date_s or "").strip(), (time_s or "").strip()
    if not time_s and " " in date_s:  # date and time in one column
        for df in DATE_FORMATS:
            for tf in TIME_FORMATS:
                try:
                    return datetime.strptime(date_s, f"{df} {tf}")
                except ValueError:
                    pass
    d = None
    for df in DATE_FORMATS:
        try:
            d = datetime.strptime(date_s, df)
            break
        except ValueError:
            pass
    if d is None:
        return None
    for tf in TIME_FORMATS:
        try:
            t = datetime.strptime(time_s, tf).time()
            return datetime.combine(d.date(), t)
        except ValueError:
            pass
    return None


def load_sales(paths, amount_col=None):
    sales = []
    for p in paths:
        with open(p, newline="", encoding="utf-8-sig") as f:
            reader = csv.DictReader(f)
            cols = {c.lower().strip(): c for c in (reader.fieldnames or [])}
            date_c = next((cols[c] for c in cols if c == "date" or c.endswith(" date") or c == "datetime"), None)
            time_c = next((cols[c] for c in cols if c == "time" or c.endswith(" time")), None)
            amt_c = cols.get(amount_col.lower()) if amount_col else next((cols[c] for c in AMOUNT_COLUMNS if c in cols), None)
            status_c = cols.get("status")
            txn_c = cols.get("transaction id") or cols.get("payment id")
            if not date_c or not amt_c:
                sys.exit(f"{p}: could not find date / amount columns. Columns are: {', '.join(reader.fieldnames or [])}\n"
                         f"Use --amount-col to name the amount column.")
            by_txn = {}
            for r in reader:
                if status_c and r.get(status_c, "").strip().lower() not in ("", "completed", "complete"):
                    continue
                amt = parse_amount(r.get(amt_c))
                when = parse_dt(r.get(date_c), r.get(time_c) if time_c else "")
                if amt is None or when is None:
                    continue
                key = r.get(txn_c) if txn_c else None
                if key:  # item-level exports: one row per item, combine by transaction
                    if key in by_txn:
                        by_txn[key]["amount"] += amt
                    else:
                        by_txn[key] = {"time": when, "amount": amt}
                else:
                    sales.append({"time": when, "amount": amt})
            sales.extend(by_txn.values())
    return [s for s in sales if s["amount"] > 0]


# ---------------------------------------------------------------- report
def money(v):
    return f"${v:,.2f}"


def build_report(groups, sales, ratio, mode):
    out = []
    what = "phones & watches" if mode == "phones" else "all Bluetooth devices"
    out.append("# Show report\n")
    out.append(f"Bluetooth counts: {what}. Visitors = stops x {ratio:g} (calibration ratio). "
               "Camera counts are people and are not scaled.\n")

    summary = []
    matched = set()
    for (label, day, src), rows in sorted(groups.items(), key=lambda kv: (kv[0][1], kv[0][0], kv[0][2])):
        cam = src == "camera"
        rows.sort(key=lambda r: (r["time"] or datetime.min, r["boot"]))
        timed = [r for r in rows if r["time"]]
        start = timed[0]["time"] if timed else None
        end = timed[-1]["time"] if timed else None
        minutes = len(rows)
        stops = sum(r["stops"] for r in rows)
        passed = sum(r["passed"] for r in rows)
        visitors = stops if cam else stops * ratio
        avg_near = sum(r["near"] for r in rows) / minutes if minutes else 0
        background = min(r["near"] for r in rows) if rows else 0

        show_sales = []
        if start:
            for i, s in enumerate(sales):
                if start - timedelta(minutes=1) <= s["time"] <= end + timedelta(minutes=1):
                    show_sales.append(s)
                    matched.add(i)
        revenue = sum(s["amount"] for s in show_sales)
        n_sales = len(show_sales)

        summary.append({
            "label": label + (" (camera)" if cam else ""), "day": day, "hours": minutes / 60, "visitors": visitors, "avg": avg_near,
            "sales": n_sales, "revenue": revenue,
        })

        out.append(f"\n## {label} - {day}" + (" (camera)" if cam else " (Bluetooth)") + "\n")
        if start:
            out.append(f"{start:%H:%M}-{end:%H:%M}, {minutes / 60:.1f} hours logged\n")
        else:
            out.append(f"{minutes / 60:.1f} hours logged (no clock time: open the phone page during the show to set it)\n")
        out.append("| Metric | Value |\n|---|---|")
        if cam:
            out.append(f"| People who passed | {passed} |")
            out.append(f"| Stopped at booth | {stops} |")
            out.append(f"| Draw rate (stopped / passed) | {stops / passed:.0%} |" if passed else "| Draw rate | - |")
            out.append(f"| Passersby per minute | {avg_near:.1f} |")
        else:
            out.append(f"| Est. visitors (stopped at booth) | {visitors:.0f} |")
            out.append(f"| Avg nearby per minute | {avg_near:.1f} |")
            out.append(f"| Background (lowest minute) | {background} |")
        if sales:
            out.append(f"| Sales | {n_sales} |")
            out.append(f"| Revenue | {money(revenue)} |")
            if n_sales:
                out.append(f"| Average sale | {money(revenue / n_sales)} |")
            if visitors:
                out.append(f"| Conversion (sales / visitors) | {n_sales / visitors:.0%} |")
                out.append(f"| Revenue per visitor | {money(revenue / visitors)} |")
        out.append("")

        if timed:
            hours = defaultdict(lambda: {"near": [], "stops": 0, "sales": 0, "revenue": 0.0})
            for r in timed:
                h = hours[r["time"].hour]
                h["near"].append(r["near"])
                h["stops"] += r["stops"]
            for s in show_sales:
                h = hours[s["time"].hour]
                h["sales"] += 1
                h["revenue"] += s["amount"]
            busiest = max(hours, key=lambda k: hours[k]["stops"])
            head = ("| Hour | Passersby / min | Stopped |" if cam else "| Hour | Avg nearby | Visitors |") + (" Sales | Revenue |" if sales else "")
            out.append(head)
            out.append("|---|---|---|" + ("---|---|" if sales else ""))
            for hr in sorted(hours):
                h = hours[hr]
                avg = sum(h["near"]) / len(h["near"]) if h["near"] else 0
                mark = " <- busiest" if hr == busiest and len(hours) > 1 else ""
                line = f"| {hr:02d}:00{mark} | {avg:.1f} | {h['stops'] * (1 if cam else ratio):.0f} |"
                if sales:
                    line += f" {h['sales']} | {money(h['revenue'])} |"
                out.append(line)
            out.append("")

    if len(summary) > 1:
        out.append("\n## All shows\n")
        head = "| Show | Day | Hours | Visitors | Visitors/hr |" + (" Sales | Revenue | $/visitor |" if sales else "")
        out.append(head)
        out.append("|---|---|---|---|---|" + ("---|---|---|" if sales else ""))
        for s in summary:
            line = (f"| {s['label']} | {s['day']} | {s['hours']:.1f} | {s['visitors']:.0f} | "
                    f"{(s['visitors'] / s['hours']) if s['hours'] else 0:.0f} |")
            if sales:
                pv = money(s["revenue"] / s["visitors"]) if s["visitors"] else "-"
                line += f" {s['sales']} | {money(s['revenue'])} | {pv} |"
            out.append(line)
        out.append("")

    if sales and len(matched) < len(sales):
        out.append(f"\n{len(sales) - len(matched)} sale(s) fell outside any logged show time and were not counted.\n")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser(description="Combine BoothCounter CSVs with sales exports into a per-show report.")
    ap.add_argument("counter_csv", nargs="+", help="CSV(s) downloaded from the counter's phone page")
    ap.add_argument("--sales", nargs="*", default=[], help="sales export CSV(s): Square, PayPal, or date,time,amount")
    ap.add_argument("--amount-col", help="name of the amount column, if it isn't detected")
    ap.add_argument("--mode", choices=["phones", "all"], default="phones", help="count phones/watches only (default) or all devices")
    ap.add_argument("--people-per-stop", type=float, default=1.0,
                    help="calibration: hand-counted visitors / counter stops (default 1.0)")
    ap.add_argument("--out", help="also save the report to this Markdown file")
    a = ap.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    rows = load_counter(a.counter_csv, a.mode)
    if not rows:
        sys.exit("No counter rows found. Is this the CSV from the counter's Download CSV button?")
    sales = load_sales(a.sales, a.amount_col) if a.sales else []
    report = build_report(group_shows(rows), sales, a.people_per_stop, a.mode)
    print(report)
    if a.out:
        with open(a.out, "w", encoding="utf-8") as f:
            f.write(report + "\n")
        print(f"\nSaved {a.out}")


if __name__ == "__main__":
    main()

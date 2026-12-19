# Benchmark charts

A single-page, dependency-free chart view. It reads `data.json` and draws one
line chart per benchmark, with one line per target.

## Open it

Open `index.html` in a browser. If the browser blocks `data.json` on `file://`,
the page asks you to pick `data.json` with the **Load data** button.

Or serve the folder:

```
cd bench-viz
python -m http.server 8123 --bind 127.0.0.1
```

Then open http://127.0.0.1:8123/.

## Add a run

Add one object to `runs` in `data.json`:

```json
{
  "id": "2027-01-15-my-pc",
  "date": "2027-01-15",
  "label": "My test run",
  "machine": "Windows, my CPU, Haxe 4.3.7",
  "results": {
    "binarytrees_15_time": { "cpp": 91, "hlc": 650 }
  }
}
```

- `date` is `YYYY-MM-DD`. The chart puts runs in file order; keep them sorted
  by date.
- `results` keys are benchmark ids from `benchmarks`. Values are a map of
  target id to number. You can add only the benchmarks you measured.
- New benchmark? Add an entry to `benchmarks` with `group`, `label`, `unit`,
  and `lowerIsBetter`. A new group goes in `groups`.
- New target? Add an entry to `targets` with `label` and `color`.

Targets can be shown or hidden by clicking them in the legend. The latest
value and the change from the previous run show in the table below the chart.

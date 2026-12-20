import json
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from ab_env import replace_once, snapshot
from ab_load import batch, paced, upload
from ab_report import aggregate, report
from run_ab import arguments, matrix, traced_calls


def sample(version, number, qps):
    return dict(version=version, round=number, qps=qps, mode="measure", id=f"{version}-{number}",
                case="keep", workers=2, size=0, successful_requests=50, failed_requests=0,
                latency_p50_ms=1, latency_p95_ms=2, latency_p99_ms=3, transfer_mib_s=10,
                cpu_avg_percent=25, cpu_ms_per_op=0.5, rss_peak_mib=20, client_cpu_percent=0)


class PairTests(unittest.TestCase):
    def test_alternate_and_no_duplicate_static_sizes(self):
        args = SimpleNamespace(cases=["keep", "download"], workers=[4], profile="full",
                               rounds=2, sizes=[262144, 1048576])
        rows = list(matrix(args))
        self.assertEqual(len(rows), 12)
        self.assertEqual([s["version"] for s in rows[:4]], list("ABBA"))
        self.assertEqual(len({s["id"] for s in rows}), 12)

    def test_default_smoke(self):
        with patch.object(sys, "argv", ["run_ab.py"]):
            plan = list(matrix(arguments()))
        self.assertEqual(len(plan), 20)
        self.assertTrue(all(s["workers"] <= 2 for s in plan))

    def test_list_rows(self):
        with patch.object(sys, "argv", ["run_ab.py"]):
            self.assertEqual(arguments().list_rows, 1)
        with patch.object(sys, "argv", ["run_ab.py", "--cases", "list", "--list-rows", "10000"]):
            self.assertEqual(arguments().list_rows, 10000)
        for value in ("0", "10001"):
            with patch.object(sys, "argv", ["run_ab.py", "--list-rows", value]):
                with patch.object(sys, "stderr"), self.assertRaises(SystemExit):
                    arguments()

    def test_small_download_sizes(self):
        with patch.object(sys, "argv", ["run_ab.py", "--cases", "download", "--sizes", "1,4096"]):
            self.assertEqual([s["size"] for s in matrix(arguments())], [1, 1, 4096, 4096])
        with patch.object(sys, "argv", ["run_ab.py", "--cases", "download", "range", "--sizes", "4096"]):
            with patch.object(sys, "stderr"), self.assertRaises(SystemExit):
                arguments()

    def test_contention_uses_independent_client_groups(self):
        with patch.object(sys, "argv", ["run_ab.py", "--cases", "contention", "--workers", "56",
                                       "--downloaders", "8", "--sizes", "524288"]):
            args = arguments()
        self.assertEqual(args.downloaders, 8)
        self.assertEqual([(s["workers"], s["size"]) for s in matrix(args)], [(56, 524288)] * 2)
        rows = [sample(v, 1, 100) | dict(case="contention", upload_qps=40, download_qps=60,
                                        tmp_peak=7, fd_peak=90) for v in "AB"]
        metrics = {r["metric"]: r["B"] for r in aggregate(rows, 1)}
        self.assertEqual([metrics[k] for k in ("upload_qps", "download_qps", "tmp_peak", "fd_peak")],
                         [40, 60, 7, 90])

    def test_medians_and_spread(self):
        rows = [sample(v, n, qps + offset) for v, offset in (("A", 0), ("B", 25))
                for n, qps in enumerate((100, 101, 95), 1)]
        values = {row["metric"]: row for row in aggregate(rows, 3)}
        self.assertEqual(values["qps"]["A"], 100)
        self.assertEqual(values["qps"]["B_min"], 120)
        self.assertAlmostEqual(values["qps"]["delta_pct"], 25)
        self.assertFalse(values["qps"]["overlap"])
        self.assertIsNone(values["client_cpu_percent"]["delta_pct"])

    def test_mixed_report_uses_complete_stage_pairs_only(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            meta = dict(profile="full", mode="measure", baseline="test", state="complete",
                        planned=2, rounds=1)
            (out / "manifest.json").write_text(json.dumps(meta))
            rows = [sample(v, 1, 100) | {"case": "mixed"} for v in "AB"]
            (out / "runs.jsonl").write_text("\n".join(map(json.dumps, rows)))
            for row in rows:
                path = out / row["id"]
                path.mkdir()
                (path / "batch.stages.json").write_text(json.dumps(
                    {"columns_ms": ["upload", "list"], "samples": [[1, 7], [3, 9]]}))
                report(out)
                summary = (out / "summary.csv").read_text()
                if row["version"] == "A":
                    self.assertNotIn("stage_", summary)
            self.assertIn("stage_upload_mean_ms,2.0,2.0", summary)
            self.assertIn("stage_list_mean_ms,8.0,8.0", summary)

    def test_invalid_pairs(self):
        a, b = sample("A", 1, 80), sample("B", 1, 99)
        self.assertEqual(list(aggregate([a], 1)), [])
        self.assertEqual(list(aggregate([a, b], 2)), [])
        for change in (dict(mode="stat"), dict(failed_requests=1), dict(successful_requests=0)):
            self.assertEqual(list(aggregate([a, b | change], 1)), [])
        with self.assertRaises(ValueError):
            list(aggregate([a, a, b], 1))

    def test_report_replay(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            meta = dict(profile="smoke", mode="measure", baseline="test", state="complete",
                        planned=2, rounds=1)
            (out / "manifest.json").write_text(json.dumps(meta))
            (out / "runs.jsonl").write_text("\n".join(json.dumps(sample(v, 1, 100)) for v in "AB"))
            report(out)
            initial = (out / "report.md").read_text()
            report(out)
            self.assertIn("仅作流程检查", initial)
            self.assertEqual((out / "report.md").read_text(), initial)
            self.assertIn("latency_p99_ms", (out / "summary.csv").read_text())


class FixtureTests(unittest.TestCase):
    def test_mixed_stage_times_match_successful_transactions(self):
        payload = bytes(64)
        key = b"test-000000000000"
        responses = [
            (b'{"files":[{"file_name":"test-0.bin","file_id":1}]}', {}),
            (key + payload[len(key):], {}),
            (b'{"ok":true}', {}),
        ]
        with tempfile.TemporaryDirectory() as directory, \
                patch("ab_load.upload", side_effect=[None, OSError("failed")]), \
                patch("ab_load.request", side_effect=responses):
            raw = Path(directory) / "batch.json"
            result = batch(1, "mixed", ["token"], payload, 1, 2, "test", raw)
            self.assertEqual(result["failed_requests"], 1)
            stages = json.loads(raw.with_suffix(".stages.json").read_text())
            self.assertEqual(stages["columns_ms"], ["upload", "list", "download", "delete"])
            first, failed = stages["samples"]
            self.assertIsNone(failed)
            self.assertEqual(len(first), 4)
            self.assertAlmostEqual(sum(first), json.loads(raw.read_text())[0][1])

    def test_baseline_directory_is_copied(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "baseline"
            source.mkdir()
            (source / "main.cpp").write_text("before")
            with patch("ab_env.SOURCES", ("main.cpp",)):
                first = snapshot(root / "A", source)
                (root / "A/main.cpp").write_text("patched port")
                self.assertEqual(first, snapshot(root / "again", source))
            self.assertEqual((source / "main.cpp").read_text(), "before")

    def test_pacing_keeps_exact_content(self):
        with patch("ab_load.time.sleep") as sleep:
            content = b"x" * 32769
            self.assertEqual(b"".join(paced([b"header", content, b"end"])), b"header" + content + b"end")
            self.assertEqual(sleep.call_count, 2)

    def test_trace_counts_only_entries_in_window(self):
        lines = ["19 9.900000 sendfile(4, 5, [0], 4096) = 4096",
                 "20 10.002000 read(7<anon_inode:[eventfd]>, ... <unfinished ...>",
                 "20 10.040000 <... read resumed> 8) = 8",
                 "19 10.062000 write(3</tmp/file>, ..., 1) = 1",
                 "19 10.099000 sendfile(4, 5, [0], 4096) = 4096",
                 "19 10.300000 epoll_ctl(5, ...) = 0"]
        self.assertEqual(traced_calls(lines, 10, 10.1), dict(eventfd_read=1, write=1, sendfile=1))

    def test_refuse_ambiguous_port(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "main.cpp"
            path.write_text("1316 1316")
            with self.assertRaises(RuntimeError):
                replace_once(path, "1316", "9000")
            self.assertEqual(path.read_text(), "1316 1316")

    def test_upload_identity_and_length(self):
        bodies = []
        for key in (b"", b"A", b"B"):
            with patch("ab_load.request") as send:
                upload(None, "test", "test.bin", b"0123456789", key)
                bodies.append(b"".join(send.call_args.args[3]).split(b"\r\n\r\n")[1].split(b"\r\n")[0])
        self.assertEqual(bodies, [b"0123456789", b"A123456789", b"B123456789"])


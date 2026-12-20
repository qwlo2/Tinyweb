#!/usr/bin/env python3
"""Build and compare a Git revision and the current Tinyweb worktree in private fixtures."""
import argparse
import hashlib
import json
import os
import platform
import re
import resource
import secrets
import shutil
import signal
import subprocess as sp
import tempfile
import time
from collections import Counter
from contextlib import contextmanager
from pathlib import Path

import ab_env as env
from ab_load import (BATCH, READ, MIB, batch, check_file_bindings, check_pipeline,
                     check_share, check_transfer_boundaries, contention, prepare, reads, register)
from ab_report import report
from run_benchmark import (ResourceSampler, detect_cpu_model, parse_positive_int_list,
                           read_process_sample)


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=("smoke", "full"), default="smoke")
    baseline = parser.add_mutually_exclusive_group()
    baseline.add_argument("--baseline", default="626ff0f")
    baseline.add_argument("--baseline-dir", type=Path, help="trusted pre-change source snapshot")
    parser.add_argument("--cases", nargs="+", choices=READ + BATCH + ("contention",), default=READ + BATCH)
    parser.add_argument("--downloaders", type=int, default=4, help="extra download clients for contention")
    parser.add_argument("--list-rows", type=int, default=1, help="files returned per list request")
    parser.add_argument("--workers", type=parse_positive_int_list)
    parser.add_argument("--sizes", type=parse_positive_int_list, help="payload bytes, comma separated")
    parser.add_argument("--rounds", type=int)
    parser.add_argument("--seconds", type=int, help="read load duration")
    parser.add_argument("--warmup", type=int, help="read warmup duration")
    parser.add_argument("--count", type=int, help="measured operations per batch")
    parser.add_argument("--rate", type=int, default=0, help="fixed requests/s via wrk2")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--mode", choices=("measure", "strace", "stat", "record"), default="measure")
    parser.add_argument("--plan", action="store_true", help="print matrix without starting anything")
    parser.add_argument("--output", type=Path, default=env.HERE / "results")
    parser.add_argument("--report", type=Path, help="regenerate report for a saved run")
    args = parser.parse_args()
    smoke = args.profile == "smoke"
    for name, default in (("rounds", 1 if smoke else 5), ("seconds", 1 if smoke else 60),
                          ("warmup", 1 if smoke else 10), ("count", 4 if smoke else 32)):
        if getattr(args, name) is None:
            setattr(args, name, default)
        if getattr(args, name) < 1:
            parser.error(f"{name} must be positive")
    if args.jobs < 1 or args.downloaders < 1 or args.rate < 0:
        parser.error("jobs and downloaders must be positive and rate non-negative")
    if not 1 <= args.list_rows <= 10000:
        parser.error("list-rows must be between 1 and 10000")
    if args.mode == "strace" and args.seconds + args.warmup > 30:
        parser.error("strace writes temporary traces; use --seconds 10 --warmup 2 or shorter")
    if args.rate and (args.seconds < 20 or args.warmup < 10 or set(args.cases).difference(READ)):
        parser.error("wrk2 requires read-only cases, --seconds >=20 and --warmup >=10")
    min_size = 1 if args.cases == ["download"] else 262144
    if args.sizes and (min(args.sizes) < min_size or max(args.sizes) > 100 * MIB):
        parser.error(f"sizes must be between {min_size} and 104857600 bytes")
    for values in (args.cases, args.workers, args.sizes):
        if values and len(set(values)) != len(values):
            parser.error("duplicate matrix entries")
    if set(args.cases).intersection(BATCH) and max(args.workers or [2 if smoke else 4]) > args.count:
        parser.error("batch count must be at least the number of workers")
    return args


def matrix(args):
    for case in args.cases:
        smoke = args.profile == "smoke"
        workers = args.workers or ([2] if smoke else ([1, 32, 128] if case in READ else [1, 4]))
        sizes = [0] if case in ("keep", "close") else [262144]
        if case in ("download", "range", "contention", *BATCH):
            sizes = args.sizes or ([262144] if smoke else [262144, 8 * MIB])
        for size in sizes:
            for concurrency in workers:
                for number in range(1, args.rounds + 1):
                    for version in ("AB" if number % 2 else "BA"):
                        yield dict(case=case, size=size, workers=concurrency, round=number,
                                   version=version, id=f"{case}-{size}-c{concurrency}-r{number}-{version}")


@contextmanager
def diagnostic(mode, pid, directory):
    if mode in ("measure", "strace"):
        yield
        return
    if mode == "stat":
        command = ["perf", "stat", "-o", "stat.txt", "-e",
                   "task-clock,cycles,instructions,cache-misses,context-switches"]
    else:
        command = ["perf", "record", "-F", "99", "--call-graph", "dwarf", "-o", "perf.data"]
    with (directory / "diagnostic.log").open("w") as stream:
        proc = sp.Popen([*command, "-p", str(pid)], cwd=directory, stdout=stream, stderr=sp.STDOUT)
        try:
            time.sleep(.3)
            if proc.poll() is not None:
                raise RuntimeError(f"诊断工具未能附加到本轮服务，检查 {directory}/diagnostic.log")
            yield
        finally:
            if proc.poll() is None:
                proc.send_signal(signal.SIGINT)
            proc.wait(timeout=15)
    if proc.returncode not in (0, -signal.SIGINT, 130):
        raise RuntimeError(f"诊断采集失败，检查 {directory}/diagnostic.log")
    if mode == "record":
        with (directory / "hotspots.txt").open("w") as stream:
            sp.run(["perf", "report", "--stdio", "--no-children"], cwd=directory,
                   stdout=stream, check=True)
    elif not (directory / "stat.txt").stat().st_size:
        raise RuntimeError("perf stat 未生成计数")


def traced_calls(lines, start, end):
    counts = Counter()
    for line in lines:
        # -f -ttt: PID, epoch, call(...). Count the entry, not a resumed syscall.
        match = re.match(r"\s*\d+\s+(\d+\.\d+)\s+(\w+)\(", line)
        if match and start <= float(match[1]) <= end:
            name = match[2]
            if name in ("read", "write") and "anon_inode:[eventfd]" in line:
                name = "eventfd_" + name
            counts[name] += 1
    return counts


def client_seconds():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return time.process_time() + usage.ru_utime + usage.ru_stime


def verify_objects(sock, root, case, count):
    rows = env.query(sock, """
        USE tinyweb;
        SELECT o.content_hash,o.storage_path,o.file_size,o.ref_count,COUNT(f.file_id)
        FROM object o LEFT JOIN file f ON f.object_id=o.object_id GROUP BY o.object_id;
    """).splitlines()
    expected = {"unique": count, "slow_upload": count, "duplicate": count + 1, "mixed": 0, "list": count,
                "keep": 0, "close": 0}.get(case, 1)
    total = 0
    for row in rows:
        digest, key, size, refs, files = row.split("\t")
        if refs != files or key != f"data/object/{digest[:2]}/{digest[2:4]}/{digest}":
            raise RuntimeError("对象引用或存储键不一致")
        with (root / key).open("rb") as stream:
            if os.fstat(stream.fileno()).st_size != int(size) or hashlib.file_digest(stream, "sha256").hexdigest() != digest:
                raise RuntimeError("物理对象长度或 SHA-256 不一致")
        total += int(files)
    physical = list((root / "data/object").glob("*/*/*"))
    if total != expected or len(physical) != len(rows) or any((root / "data/tmp").iterdir()):
        raise RuntimeError("测试后引用数、对象数量或临时文件状态异常")
    if (case == "duplicate" and len(rows) != 1) or (case in ("unique", "slow_upload") and len(rows) != count):
        raise RuntimeError("上传内容去重结果不符")


def statement_counts(sock):
    result = env.query(sock, "SHOW GLOBAL STATUS WHERE Variable_name IN "
                             "('Com_stmt_prepare','Com_stmt_execute','Com_stmt_close')")
    return {name: int(value) for name, value in (line.split() for line in result.splitlines())}


def trial(args, spec, pid, root, port, out, sock):
    case, workers, size = spec["case"], spec["workers"], spec["size"]
    users = min(workers, 4) if case in ("duplicate", "mixed") else 1
    workload = "duplicate" if case == "contention" else case
    cookies, payload, path = prepare(port, workload, users, size, root, sock, args.list_rows)

    def load(warm):
        if case in READ:
            return reads(port, path, root, workers, args.warmup if warm else args.seconds,
                         args.rate, out / ("warmup.txt" if warm else "wrk.txt"))
        if case == "contention" and not warm:
            return contention(port, cookies[0], payload, workers, args.downloaders,
                              args.seconds, pid, root, out / "clients.json")
        return batch(port, workload, cookies, payload, workers, workers if warm else args.count,
                     "warm" if warm else "measured", out / ("warmup.json" if warm else "batch.json"))

    warm = load(True)
    if warm["failed_requests"] or not warm["successful_requests"]:
        raise RuntimeError(f"预热失败 {out}")
    before = statement_counts(sock)
    with diagnostic(args.mode, pid, out):
        sampler = ResourceSampler(pid, True, .1)
        sampler.start()
        ticks = read_process_sample(pid)[0]
        trace_start = time.time()
        start = time.monotonic()
        client = client_seconds()
        try:
            row = load(False)
        finally:
            metrics = sampler.stop()
        elapsed = time.monotonic() - start
        row["client_cpu_percent"] = (client_seconds() - client) * 100 / elapsed
        trace_end = time.time()
        cpu_time = (read_process_sample(pid)[0] - ticks) / os.sysconf("SC_CLK_TCK")
    if sampler.error:
        raise RuntimeError(sampler.error)
    row.update(metrics)
    after = statement_counts(sock)
    row["mysql_statements"] = {name: after[name] - value for name, value in before.items()}
    row["cpu_avg_percent"] = cpu_time * 100 / elapsed
    row["cpu_ms_per_op"] = 1000 * cpu_time / row["successful_requests"] if row["successful_requests"] else None
    if args.mode == "strace":
        with (root / "trace").open(errors="replace") as trace:
            counts = traced_calls(trace, trace_start, trace_end)
        if not counts:
            raise RuntimeError("strace 未捕获测量区间内的调用")
        row["syscalls"] = counts
        if row["successful_requests"]:
            row["calls_per_op"] = {key: n / row["successful_requests"] for key, n in counts.items()}
    row.update(spec, mode=args.mode)
    return row


def run(args, plan, result, meta, tmp):
    endpoints = env.ports()
    port = endpoints[0]
    password = secrets.token_hex(16)
    binaries = {}
    for label, revision in (("A", meta["baseline"]), ("B", None)):
        print(f"Build {label}", flush=True)
        source = tmp / label
        meta[label] = env.snapshot(source, revision)
        binaries[label] = env.build(source, endpoints, password, args.jobs, result / f"build-{label}.log")
    with env.databases(tmp, result, endpoints, password) as sock:
        for label, binary in binaries.items():
            print(f"Lifecycle {label}", flush=True)
            with env.server(binary, tmp, result / f"server-{label}.log", port, sock) as (_, root):
                token = register(port, 0)
                env.lifecycle(f"http://{env.HOST}:{port}", token, root, sock, result / f"gate-{label}.log")
                check_file_bindings(port, token)
                check_share(port, token)
                check_pipeline(port, token)
                count = check_transfer_boundaries(port, token)
                verify_objects(sock, root, "unique", count)
                with (result / f"gate-{label}.log").open("a") as stream:
                    stream.write("six download sizes, four ranges, 416 and same-connection recovery passed\n")
                    stream.write("file owner isolation, logout, share download, slow static write, pipelined file list and close passed\n")
        for spec in plan:
            out = result / spec["id"]
            print(out.name, flush=True)
            out.mkdir()
            if spec["case"] in ("unique", "slow_upload", "mixed", "duplicate", "contention"):
                objects = args.count + spec["workers"] if spec["case"] in ("unique", "slow_upload") else spec["workers"] + 1
                if shutil.disk_usage(tmp).free < objects * spec["size"] + 256 * MIB:
                    raise RuntimeError("临时目录空间不足，缩小文件大小或批次，或切换 TMPDIR")
            with env.server(binaries[spec["version"]], tmp, out / "server.log", port, sock,
                            args.mode == "strace") as (pid, root):
                row = trial(args, spec, pid, root, port, out, sock)
                if not row["failed_requests"] and row["successful_requests"]:
                    workload = "duplicate" if spec["case"] == "contention" else spec["case"]
                    count = args.list_rows if workload == "list" else row.get("upload_count", args.count) + spec["workers"]
                    verify_objects(sock, root, workload, count)
                with (result / "runs.jsonl").open("a") as stream:
                    stream.write(json.dumps(row) + "\n")
                if row["failed_requests"] or not row["successful_requests"]:
                    raise RuntimeError(f"出现压测请求错误，检查 {out}")


def main():
    args = arguments()
    if args.report:
        report(args.report)
        return
    plan = list(matrix(args))
    if args.plan:
        print(json.dumps({"options": vars(args), "trials": plan}, default=str, indent=2))
        return
    commands = ["git", "cmake", "ctest", "mysqld", "mysql", "redis-server"]
    if set(args.cases).intersection(READ):
        commands.append("wrk2" if args.rate else "wrk")
    if args.mode != "measure":
        commands.append("strace" if args.mode == "strace" else "perf")
    missing = [cmd for cmd in commands if not shutil.which(cmd)]
    if missing or os.geteuid() == 0 or not __debug__:
        raise SystemExit(f"须使用普通用户、启用 Python 断言，缺少工具 {missing}")
    args.output.mkdir(parents=True, exist_ok=True)
    result = Path(tempfile.mkdtemp(prefix=time.strftime("%Y%m%d-%H%M%S-"), dir=args.output)).resolve()
    print(result, flush=True)
    meta = dict(vars(args), planned=len(plan), state="incomplete", host=platform.platform(),
                temporary_dir=tempfile.gettempdir(), python=platform.python_version(),
                index_sha256=hashlib.sha256((env.ROOT / "resources/index.html").read_bytes()).hexdigest(),
                cpu=detect_cpu_model(), cpus=sorted(os.sched_getaffinity(0)),
                head=env.git("rev-parse", "HEAD"), git_status=env.git("status", "--short"),
                versions={cmd: sp.getoutput(cmd + " --version").splitlines()[0]
                          for cmd in ("cmake", "g++", "mysqld", "redis-server")})
    meta["baseline"] = (args.baseline_dir.resolve(strict=True) if args.baseline_dir else
                        env.git("rev-parse", "--verify", "--end-of-options", args.baseline + "^{commit}"))
    manifest = result / "manifest.json"
    (result / "runs.jsonl").touch()
    manifest.write_text(json.dumps(meta, default=str, indent=2))
    def stop(signum, frame):
        raise SystemExit(128 + signum)

    signal.signal(signal.SIGTERM, stop)
    try:
        with tempfile.TemporaryDirectory(prefix="tiny-ab-") as directory:
            run(args, plan, result, meta, Path(directory))
        meta["state"] = "complete"
    finally:
        manifest.write_text(json.dumps(meta, default=str, indent=2))
        report(result)
        print(result / "report.md", flush=True)


if __name__ == "__main__":
    main()

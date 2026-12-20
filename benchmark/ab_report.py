"""Aggregate complete pairs only. The JSONL journal stays usable on interruption."""
import csv
import json
import statistics
from collections import defaultdict

METRICS = ("qps", "latency_p50_ms", "latency_p95_ms", "latency_p99_ms", "transfer_mib_s",
           "cpu_avg_percent", "cpu_ms_per_op", "rss_peak_mib", "client_cpu_percent",
           "upload_qps", "download_qps", "upload_p99_ms", "download_p99_ms", "tmp_peak", "fd_peak")


def aggregate(rows, repeats):
    groups = defaultdict(dict)
    for row in rows:
        if row["mode"] != "measure":
            continue
        key = row["case"], row["size"], row["workers"]
        sample = row["round"], row["version"]
        if sample in groups[key]:
            raise ValueError(f"重复样本 {key} {sample}")
        groups[key][sample] = row
    for (case, size, workers), samples in groups.items():
        expected = {(r, v) for r in range(1, repeats + 1) for v in "AB"}
        if set(samples) != expected or any(row["failed_requests"] or not row["successful_requests"]
                                           for row in samples.values()):
            continue
        stages = tuple(k for k in samples[1, "A"] if k.startswith("stage_"))
        for metric in METRICS + stages:
            values = [[samples[r, v].get(metric) for r in range(1, repeats + 1)] for v in "AB"]
            if any(None in series for series in values):
                continue
            a, b = values
            left, right = map(statistics.median, values)
            yield dict(case=case, size=size, workers=workers, metric=metric,
                       A=left, B=right, delta_pct=(right / left - 1) * 100 if left else None,
                       A_min=min(a), A_max=max(a), B_min=min(b), B_max=max(b),
                       overlap=max(min(a), min(b)) <= min(max(a), max(b)))


def report(result):
    meta = json.loads((result / "manifest.json").read_text())
    rows = [json.loads(line) for line in (result / "runs.jsonl").read_text().splitlines()]
    for row in rows:
        if row["case"] != "mixed" or row["failed_requests"]:
            continue
        path = result / row["id"] / "batch.stages.json"
        if path.is_file():  # 旧版批次只记录整笔事务
            data = json.loads(path.read_text())
            for name, values in zip(data["columns_ms"], zip(*data["samples"])):
                row[f"stage_{name}_mean_ms"] = statistics.fmean(values)
    summary = list(aggregate(rows, meta["rounds"]))
    lines = ["# Tinyweb A/B", "", f"状态 {meta['state']} · {meta['profile']} · {meta['mode']}",
             f"基线 {meta['baseline']}，工作区输入摘要 {meta.get('B', '未生成')}。",
             f"本次记录 {len(rows)} 轮，计划 {meta['planned']} 轮。",
             "原始值见 runs.jsonl 和各轮目录。mixed 按完整事务计，其他场景按请求计。", ""]
    if "list" in meta.get("cases", []):
        lines += [f"list 每次返回 {meta.get('list_rows', 1)} 条记录。", ""]
    if "contention" in meta.get("cases", []):
        lines += [f"contention 的并发列仅计上传，另有 {meta['downloaders']} 个独立下载客户端。"
                  "分项速率和 P99 分开比较，tmp_peak 和 fd_peak 是采样峰值。", ""]
    if meta["mode"] != "measure" or meta["profile"] == "smoke" or meta["rounds"] < 3:
        lines.append("仅作流程检查或诊断，不能据此判断性能变化。")
    if summary:
        with (result / "summary.csv").open("w", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=summary[0].keys())
            writer.writeheader()
            writer.writerows(summary)
        lines += ["", "只汇总完整且无请求错误的组合。变化为 B 相对 A 的中位数变化。",
                  "区间是各轮最小值至最大值，重叠时收益待确认。", "",
                  "| 场景 | 字节 | 并发 | 指标 | A | B | 变化 | 区间重叠 |",
                  "|---|---:|---:|---|---:|---:|---:|---|"]
        for item in summary:
            delta = item["delta_pct"]
            change = "—" if delta is None else f"{delta:+.2f}%"
            lines.append(f"| {item['case']} | {item['size']} | {item['workers']} | "
                         f"{item['metric']} | {item['A']:.3f} | {item['B']:.3f} | {change} | "
                         f"{'是' if item['overlap'] else '否'} |")
    lines += ["", "## 各轮计数", "", "| 轮次目录 | 成功 | 错误 | 速率 | P99 ms | 峰值 RSS MiB |",
              "|---|---:|---:|---:|---:|---:|"]
    for row in rows:
        lines.append(f"| {row['id']} | {row['successful_requests']} | {row['failed_requests']} "
                     f"| {row['qps']:.2f} | {row['latency_p99_ms']:.3f} | {row['rss_peak_mib']} |")
    if meta["mode"] == "strace":
        lines += ["", "## 每次成功操作的系统调用数", "",
                  "包含测量窗口内的线程后台调用。完整计数见 runs.jsonl。", "",
                  "| 轮次 | readv | writev | sendmsg | sendfile | eventfd 读 | eventfd 写 | epoll_ctl | fdatasync | fsync |",
                  "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]
        for row in rows:
            if "calls_per_op" in row and not row["failed_requests"]:
                values = [row["calls_per_op"].get(name, 0) for name in
                          ("readv", "writev", "sendmsg", "sendfile", "eventfd_read", "eventfd_write",
                           "epoll_ctl", "fdatasync", "fsync")]
                lines.append(f"| {row['id']} | " + " | ".join(f"{x:.4f}" for x in values) + " |")
    (result / "report.md").write_text("\n".join(lines) + "\n")

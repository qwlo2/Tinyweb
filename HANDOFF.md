# Tinyweb 优化交接 · 2026-12-14

工作目录为 /home/qiu/Tinyweberever，分支 my-cloud-drive，开始时 HEAD 为 626ff0f。改动留在工作区，未暂存和提交。开始时已有「解释.txt」删除和未跟踪的 explain.md，本轮仅向 explain.md 末尾追加优化记录。请保留原文和用户的 Git 状态。

## 2026-12-15 响应写入优化与复测

用户后来明确授权测试及按结果优化。保留普通响应首次非阻塞写入，未采用单次 readv 的实验版本。18 项测试框架单测通过。五次运行共 180 个测量轮次和 20 个独立诊断轮次，均无请求错误。完整结果和限制见 [explain.md](explain.md) 最后一节。

本轮起点是未提交的工作区快照，位置为 `benchmark/results/20261215-112101-b8mk9xtk/before`。最终对照目录为 `benchmark/results/20261215-112901-2gp3h_no`，内含 response-write.patch。诊断目录为 `benchmark/results/20261215-113233-fkes1tn3`。结果目录仅在本机保存。复测时可运行以下命令。

```bash
python3 benchmark/run_ab.py --profile full --cases download keep list unique duplicate mixed --workers 8 --rounds 5 --seconds 4 --warmup 1 --count 512 --sizes 262144 --baseline-dir benchmark/results/20261215-112101-b8mk9xtk/before
python3 benchmark/run_ab.py --profile smoke --mode strace --baseline-dir benchmark/results/20261215-112101-b8mk9xtk/before
```

混合事务波动和真实磁盘下的性能仍待确认。未跑整个默认矩阵、perf 或 wrk2。以下为此前的阶段记录。

## 2026-12-15 冒烟验证进度

已新增 [隔离性能测试入口](benchmark/AB_TESTING.md)。用户授权单元测试、编译和隔离的短时冒烟。单元测试 17/17 通过，基线和工作区均完成 Release 编译、12 项 FileRouter 测试和上传生命周期回归。两个版本共 20 个短时冒烟轮次及 6 个 strace 轮次无请求错误。本机结果目录分别为 `benchmark/results/20261215-111659-edlaar4y` 和 `benchmark/results/20261215-111524-izepltxq`，由 Git 忽略。

下一步可复核 P0-C、P1，正式性能结论仍需多轮配对。此次授权不包括长时间正式压测。未运行 perf 或 wrk2。以下为前一日交接记录。

## 2026-12-14 代码进度

- buffer/buffer.h、src/buffer.cpp、src/download.cpp 涉及读缓冲复用、短写处理和下载预算。
- http/upload.h、src/upload.cpp、src/httprequest.cpp、http/httpconn.h、src/httpconn.cpp 涉及上传分隔串、流式处理和请求间状态清理。
- server/eventloop.h、src/eventloop.cpp、src/heaptimer.cpp 涉及长连接分发、唤醒合并、时间轮续期与关闭。
- 原因和取舍见 explain.md 最后一节。仅做源码检查，未编译、测试、启动服务或压测。不要把代码层面的调用次数推算当成实测收益。

## 继续时的顺序

1. 先看 git status -sb 和 git diff --stat，核对是否已有新修改。遵守 AGENTS.md，用户明确要求验证后再执行以下编译、测试和性能测量。
2. 优先完整编译和运行原有 FileRouter 测试。使用独立测试目录和可丢弃数据库运行 tests/upload_lifecycle.py，勿连接用户业务库。
3. 检查 multipart 标记在每个字节位置分包、正文中含相似标记、多文件、连续两次上传和上传中断。比对字节内容、SHA-256 和临时文件清理。
4. 覆盖 256 KiB 前后各一字节、整倍数、Range、慢客户端短写与 EAGAIN、提前 EOF。检查同一连接中下载紧跟上传，分别测试已缓冲和后续到达的请求。
5. 并发提交事件循环任务，检查没有遗漏唤醒。验证时间轮同槽续期、跨槽、整轮、关闭后 fd 复用和超时。关注连接关闭后旧任务回调的行为。
6. 业务回归通过后再按相同负载比较 CPU、常驻内存、尾延迟、sendfile 和 eventfd 调用次数。每个实际读线程会保留约 200 KB 临时空间。缺少测量依据时先不继续调参。

继续优化时关注 5 小时额度，剩余 5% 时暂停并更新本文件。

补充验证下载出错的两种情况。文件打开失败应返回 500，无效 Range 应返回含 Content-Range 的 416。两者之后再请求正常文件，检查未沿用旧范围且没有丢失已缓冲的请求。普通 eventfd 改为一次读走累计计数，留意并发入队与取走任务之间的唤醒。

完整测试方案见 [tests/TEST_PLAN.md](tests/TEST_PLAN.md)。已整理执行命令、隔离条件和验收标准，尚未执行。下一步从 P0-A 开始，P0-C 与 P1 仍需补充测试驱动。

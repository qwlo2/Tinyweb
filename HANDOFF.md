# Tinyweb 优化交接

## 2026-12-20 LT 下载短写与大目录列表

基线为 `d4ab867`，优化后构建输入摘要 `5b1d2c1aa9c4`。修复了 LT 模式下下载响应头短写后提前断开的问题。文件和分享列表改为直接追加转义内容，万条目录的服务器 CPU 时间下降约 17% 至 22%。默认线程池、数据库配置、文件持久化及 FD 生命周期不变。FD 复用窗口按要求暂缓。原始测试报告仅保存在本机，见 [explain.md](explain.md) 末节。

```bash
TMPDIR=/var/tmp python3 benchmark/check_lt_download.py
TMPDIR=/var/tmp python3 benchmark/run_ab.py --profile full --baseline d4ab867 --cases list --list-rows 10000 --workers 4,16 --sizes 262144 --rounds 4 --seconds 3 --warmup 1
TMPDIR=/var/tmp python3 benchmark/run_ab.py --profile full --baseline d4ab867 --cases list mixed unique duplicate contention download --workers 16 --sizes 262144 --count 768 --rounds 3 --seconds 2 --warmup 1
TMPDIR=/var/tmp python3 benchmark/run_ab.py --profile full --baseline d4ab867 --cases unique duplicate --workers 16 --sizes 262144 --count 1536 --rounds 4 --seconds 2 --warmup 1
TMPDIR=/var/tmp python3 benchmark/run_ab.py --profile full --baseline d4ab867 --cases download --workers 16 --sizes 262144 --rounds 4 --seconds 4 --warmup 1
```

大目录测试复用了同一物理对象，尚未评估不同对象的真实大目录、云端或长稳表现。后续若有实际慢查询样本，优先检查 MySQL 查询和取回结果耗时。

## 2026-12-20 小文件下载

保留原有 17 个未提交文件的修改。改动前工作区快照 `d1f6528fe9d5`，下载头发送改动后 `1178ed302f3c`。保持原线程数、数据库连接数与文件持久化。新增小文件下载压测支持，详见 [explain.md](explain.md) 和 [A/B 说明](benchmark/AB_TESTING.md)。本机私有快照与报告由 Git 忽略。以下命令在本轮结束时的工作区执行。

```bash
base=benchmark/results/perf-20261220-1140/before
TMPDIR=/var/tmp python3 benchmark/run_ab.py --profile full --baseline-dir "$base" --cases download --sizes 1,4096 --workers 1,16 --rounds 3 --seconds 2 --warmup 1
TMPDIR=/var/tmp python3 benchmark/run_ab.py --profile full --baseline-dir "$base" --cases download range mixed contention --workers 16 --sizes 262144 --rounds 4 --seconds 3 --warmup 1 --count 768
TMPDIR=/var/tmp python3 benchmark/run_ab.py --profile full --baseline-dir "$base" --cases contention slow --workers 16 --downloaders 4 --sizes 262144 --rounds 4 --seconds 4 --warmup 1 --count 64
```

首轮用 `a091a31` 对比的是优化前工作区，不能用最终工作区替代。额外的 TCP 分段诊断保存在本机 [measure.py](benchmark/results/perf-20261220-1140/measure.py)，使用同目录的 before 和 candidate 两个副本。下载优化的结论限于本机隔离长连接。此前记录的描述符复用窗口和 LT 模式短写问题仍在，下载优化未改变连接生命周期。

## 2026-12-20 文件池调度与资源复核

基线为上轮未提交工作区快照，保存在本机 `benchmark/results/scheduling-20261220/before`。构建摘要 `2880ffce6c08` → `30b105768a46`。取消上传延期发布。存在分片锁等待者时，新到的下载与普通任务交替出队。线程和数据库配置不变。上传占多数时收益明确，下载占多数时 4+12 的下载 P99 增加约 0.25 ms。详见 [explain.md](explain.md) 末节。

在仓库根目录执行以下命令复现。原始数据及快照受 Git 忽略。新环境先按 [A/B 说明](benchmark/AB_TESTING.md) 准备可信基线快照。

```bash
base=benchmark/results/scheduling-20261220/before
TMPDIR=/var/tmp python3 benchmark/run_ab.py --baseline-dir "$base" --profile full --sizes 262144 --cases contention --workers 56 --downloaders 8 --rounds 4 --seconds 3 --warmup 1
TMPDIR=/var/tmp python3 benchmark/run_ab.py --baseline-dir "$base" --profile full --sizes 262144 --cases contention --workers 4 --downloaders 12 --rounds 4 --seconds 3 --warmup 1
TMPDIR=/var/tmp python3 benchmark/run_ab.py --baseline-dir "$base" --profile full --sizes 262144 --cases contention download --workers 12,16 --downloaders 4 --rounds 4 --seconds 3 --warmup 1
TMPDIR=/var/tmp python3 benchmark/run_ab.py --baseline-dir "$base" --profile full --sizes 262144 --cases mixed duplicate unique download range --workers 16,32 --rounds 3 --count 768 --seconds 2 --warmup 1
```

未做云端和长稳测试。后续优先检查真实流量下下载尾延迟、持续写入时的 FD 和临时目录占用。短测未支持进一步增加调度规则。未提交或推送，后续默认额度停止线恢复为剩余 30%。

## 2026-12-19 同哈希上传与下载争用

本轮基于未提交工作区，保持 4/4/4 线程。下载排队且首次发布抢锁失败时上传让出文件线程一次。完整编译、12 项独立测试、隔离生命周期回归通过。专项与常规各 24 轮，结果见 explain.md 末节。重点关注高并发临时文件、FD 峰值及混合 P99，下次优先做长稳复核。未提交，后续额度恢复剩余 30% 停止。

本机原始数据在 benchmark/results/contention-20261219/ 下的 targeted 和 20261219-200239-cjp1ydaa。复测命令在仓库根目录执行。

```bash
TMPDIR=/var/tmp PYTHONPATH=benchmark python3 -u benchmark/results/contention-20261219/stress.py current rerun 4 12+4 56+8 4+12
TMPDIR=/var/tmp PYTHONPATH=benchmark python3 -u benchmark/results/contention-20261219/compare.py current --cases duplicate unique mixed download --workers 16 --rounds 3 --seconds 2 --warmup 1 --count 768
```

## 2026-12-19 上传分片目录

保留已有工作区改动。启动时建立并统一同步 256 个一级目录，二级分片仍按需创建。新分片少一次目录同步和一次文件状态查询。未改变线程、连接、哈希锁设计及事务顺序。见 [explain.md](explain.md) 末节和[最终对照](benchmark/results/persist-20261219/20261219-195355-6y4546n8/report.md)。同哈希竞争、混合下载等待仍未解决。未提交推送。

## 2026-12-19 文件列表查询优化

保留原有未提交改动。基线构建输入摘要 `c5fc4a812467`，最终版 `e96f23a4c995`。本轮业务修改限于 Pool/sqlconnpool.h 和 src/upload.cpp，每条连接复用一条列表查询语句。benchmark/ab_load.py 补充列表顺序、大小、空结果和失效会话回归。资源配置未变。

4、16、32 并发单行列表吞吐分别增加 10.61%、9.94%、12.26%。双满载下列表与首页均未出现吞吐回退。最终对照 100 轮无请求错误。没有合入提前会话校验，该候选在双满载下使首页吞吐下降约 56%。文件池轮流出队会拖慢上传，同哈希锁竞争仍在。未验证云端、长稳和大目录吞吐。详见 [explain.md](explain.md) 末节和[本地复现步骤](benchmark/results/fixed-queue-20261219/README.md)。未提交推送。

## 2026-12-19 瓶颈定位

只增加诊断记录，保留上轮未提交代码。工作区构建摘要 `c5fc4a812467`。61 轮有效隔离测试无请求错误。列表从 16 到 32 并发吞吐近乎不变，数据库任务排队 0.77 → 1.87 毫秒。16 并发混合下载在文件池排队 4.18 毫秒，执行 0.37 毫秒。全新上传的持久化同步占执行约 62%。同对象重复上传的哈希锁等待占执行约 68%。未插桩版本分散到 16 个已存在对象后吞吐为同对象的 2.21 倍，这是负载差异。

详见 [explain.md](explain.md) 末节和[本机复现说明](benchmark/results/bottleneck-20261219/README.md)。未验证大目录、云端与长稳。未改服务配置、未提交推送。本次临时下限剩余 5%，后续恢复剩余 30%。

## 2026-12-19 固定配置下的响应构建

以 `7417de7` 为基准，工作区构建输入摘要为 `c5fc4a812467`。复用响应路径，分段写头，移动正文。首页、1 KiB 正文与 Range 响应的组件 CPU 时间分别下降 44.56%、34.20%、38.70%。线程和连接池配置不变。

三组隔离 A/B 共 112 轮，0 个请求错误。两版 Release、12 项 FileRouter、生命周期及业务回归、组件校验和压测框架 20 项单测通过。业务吞吐未见稳定提升。列表三组吞吐中位数低 0.37% 至 1.96%，P99 偏高，重复上传 P99 也偏高，无法排除回退。详见 [explain.md](explain.md) 末节和[本地数据](benchmark/results/response-20261219/)。数据受 Git 忽略。

因进一步收益有限停止，未跑云端或长稳，未提交推送。本轮临时额度下限为剩余 5%，后续恢复剩余 30%。

## 2026-12-19 防御性编程精简与复查

保留此前未提交改动。本轮工作区摘要 `6f44133166e2`，三次隔离冒烟合计 60 轮，均无请求错误。最终版和 0fbf271 各接入 32 个短连接，首次 accept4 成功后两类设置文件状态的 fcntl 调用合计由 64 降至 0。此次未测吞吐收益。

[修改清单与复查说明](docs/defensive_programming_review.md)记录了改动前的证据和最终状态。[本地归档](benchmark/results/defensive-20261219.zip)含可复跑的定向检查、跟踪和测试报告，受 Git 忽略。未验证正常退出时完整的析构顺序、随机源故障注入、备用 LSM、云端及长稳负载。上传最大用户 ID 的业务含义待确认，保留原判断。未提交或推送。此次额度下限 5%，后续恢复剩余 30%。

## 2026-12-18 23:55 固定配置复测

本轮从包含摘要编码改动的工作区开始。保留云盘数据响应直接尝试非阻塞写出，缩短 Redis 会话校验的连接占用时间。上传仍使用原有 I/O 池回写。三个工作池各 4 线程，MySQL 4 连接、Redis 2 连接，未改配置，未访问云端，未提交或推送。

两版 Release、12 项 FileRouter、上传生命周期、账号隔离及分享等检查通过。20 项压测框架单测通过。5 组本地实验共 194 轮无请求错误。16 并发列表单次 CPU 降约 7% 至 8%，吞吐中位数下降约 1% 至 2%。混合吞吐改善未确认。短连接 P99 偏高且波动，原因未定。详见 [explain.md](explain.md) 末节。[归档](benchmark/results/dispatch-20261218.zip)含原始结果、复现步骤、源码增量及临时探针，受 Git 忽略，换机需另带。

4 个账号、16 并发下每笔混合事务的下载任务在文件池平均排队 3.81 毫秒，执行 0.33 毫秒。避免直接提高下载优先级导致上传饥饿。当前停止继续改代码，如需评估调度变化，应先确定可接受的上传 P99 和吞吐目标。5 小时额度仍按剩余 30% 停止。

## 2026-12-18 固定配置收尾

以 0fbf271 为基准，沿用 4 文件线程与 4 个 MySQL 连接。上传复用 server/sha256.h 中的摘要编码，删除流式格式化。两版 Release、路由及生命周期测试和 18 轮业务对照通过。仅确认编码更快，未确认请求吞吐改善。数据见 benchmark/results/20261218-123300-xgpsj21c，含 hex.cpp 和 hex.txt。接近 30% 剩余额度停止。未提交，未连接云端。下轮优先定位混合事务的等待时间。

## 2026-12-17 16:25 固定配置优化完成

**当前配置为文件、I/O、数据库任务各 4 线程，MySQL 4 连接，Redis 2 连接。** 此结论覆盖以下旧记录里的 16/16 默认值。按用户约定后续在 5 小时额度剩余 30% 时停止。云端链路已关闭，未重连。无提交或推送。

- 以 73a8311 为基准，同机隔离对照。工作区构建输入摘要 89b59e3d79 开头，4 个 A/B 实验共 140 轮。实测两版均为 17 线程。下载、Range、列表的单位 CPU 分别下降约 31%、31%、26%。新上传收益小，混合事务吞吐及短连接 P99 存在波动。详见 [explain.md](explain.md) 最后一节。
- 语句按连接持有，每次调用重新绑定参数，SQL 文本仅拼接整数，不改锁顺序和事务边界。数据库池、下载、上传及压测脚本有改动。脚本新增跨账号校验和预处理语句计数。[归档](benchmark/results/fixed-20261217.zip) 及同名目录受 Git 忽略，换机请另带。附两个中间阶段还原补丁，只用于独立快照。
- 未在云端或持续满载下复测。审计中进程退出后 MySQL 语句数归零。旧代码在 WebServer 和 SqlConnPool 析构路径都调用 ClosePool，正常退出时的重复清理仍需单独核实。本轮隔离测试通过终止进程结束，未覆盖该 C++ 析构顺序。

## 2026-12-17 12:54 已完成本地优化

本次用户授权修改代码。仅本轮使用 5 小时额度剩余 5% 停止，后续恢复剩余 30% 停止。云端链路已由用户关闭，不再尝试连接。保留之前所有文档内容，未提交或推送。

- 修改 Pool/threadpool.h、server/webserver.h、src/webserver.cpp、src/main.cpp，拆开池参数。文件线程和 MySQL 客户端连接均为 16，I/O 与数据库任务线程各 4，Redis 连接 2。旧云端对照把 SQL 客户端数量和 DB 线程数一起改变，不能当作当前代码的云端结果。
- 修改 src/upload.cpp、src/httpconn.cpp，减少文件列表 SQL 往返和序列化分配。查询只拼接内部无符号用户 ID，不要用同样写法拼接请求文本。保留对象锁、事务和落盘语义。
- 详见 [实测结果](explain.md) 末节、[对比 CSV](benchmark/results/pool-opt-20261217/comparison.csv) 和 [归档](benchmark/results/pool-opt-20261217.zip)。结果目录被 Git 忽略。首次沙箱不允许回环套接字，后续 MySQL 无法在仓库路径初始化，改用 /var/tmp 的独立 ext4 目录后完成 36 + 18 + 60 轮，均无记录的请求失败。6 次 Release 构建各 12 项路由测试通过，两个常规 A/B 共 4 次生命周期回归通过。当前最终构建输入为 e647344d4 开头，基准为 73a8311。
- 正式部署前注意每实例 16 个 SQL 连接的预算及内存增加。后续若有云端资源，优先在同一主机复测实际配置及持续负载。没有改部署、网络或数据库服务端设置。

## 2026-12-17 12:33 后续测试收尾

**测试已结束，业务代码和默认配置未改，等用户确认优化。** 详见 [explain.md](explain.md) 末节。新主机 ubuntu@119.29.56.56，云端工作目录 /home/ubuntu/twdiag.5fN6JWOx/suite 约 6.3 MiB，保留便于追溯。已确认测试服务退出、1316 无监听。仅本次进程提高 FD 软限额。用户规定 5 小时剩余 30% 时停止，本次结束时仍高于阈值。

- 本机 [归档](benchmark/results/complete-20261217.zip) 和同名目录受 Git 忽略，换机请另带。README.md 给出复测命令和限制。优先查看 confirm.csv、queue.csv、matrix.csv、soak.csv、network.csv。
- 36 轮分段计时和 48 轮无埋点对照均完成。4 文件线程和 4 个客户端连接为默认值。16/16 在此次新上传、混合负载较快，同哈希重复上传仍受串行等待限制。若用户决定采用新配置，先确认数据库连接预算和默认参数，再用相同矩阵验收。禁止直接套用本轮临时改动。
- 首轮 suite.py 返回 1。慢下载用 4 个账号读取仅账号 0 拥有的文件，有 12 次 HTTP 500。原样本保留在 tests/slow.json。修正后的 retest.py 用 4 条连接共享正确账号，慢下载 16/16、慢上传 16/16、Range 64/64 通过。其他阶段独立执行，原始日志包含 1800 秒完成记录。未修改无文件访问的 HTTP 状态码。
- 跨机隧道测试成功，额外公网 1316 TCP 直连超时，direct.jsonl 无有效记录。若必须验证直连，先由云端管理方核实安全组和网络路径。此前的公网样本对应旧 IP，不能混用。

## 2026-12-17 11 时新云主机上传诊断

**本阶段完成，等待用户决定优化方向。** 新地址 119.29.56.56 使用 ubuntu 公钥成功登录。云端私有目录 `/home/ubuntu/twdiag.5fN6JWOx` 约 13 MiB。该机 4 核、7.4 GiB、ext4，安装了 wrk 和 LuaJIT 依赖。和旧主机构建输入 SHA-256 相同（5b054b56 开头），云盘及主机环境不同，不能用两次速率差衡量代码收益。未修改业务源码、数据库配置及内核参数。只在临时副本埋点，已核实测试进程退出。SSH 使用 ubuntu，用户提供的 ubuntun 未通过认证。

本机数据在 `benchmark/results/stages-20261217/`，同级 ZIP 包含复测脚本、说明、原始数据及三份 SVG 火焰图。目录受 Git 忽略，换机需另带归档。主表为 summary.csv 和 queue.csv。先看 [explain.md](explain.md) 最后一节。56 轮 × 512 次上传计时，4 个 Release 构建均通过 12 项路由测试，三组上传矩阵均通过上传生命周期回归。另做 3 场独立 perf 采样及 145 秒整盘采样。首次尝试错误地套用全唯一对象断言，第二次隔离 MySQL 套接字尚未就绪。已改用输入摘要逐项校验，并仅在测试工具副本中等待私有 socket，失败尝试排除在正式数据外。

16 并发时文件线程池排队占平均客户端耗时约 74%。建议下一步在隔离副本单独对照 4 和 8 个文件工作线程，保持网络线程与连接池不变。观察延迟、锁等待、连接等待、吞吐及持久化耗时后再决策。尚未开展线程数对照、长稳、跨机带宽、文件大小梯度或空闲连接测试。用户要求 5 小时额度剩余 30% 时停止，本次阶段结束时仍高于该值。

## 2026-12-17 云端隔离压测完成

**等待用户决定是否优化。** 已通过 ubuntu 公钥进入云端。云端主机 Ubuntu 24.04，4 vCPU，7.4 GiB 内存，/tmp 位于 vda2 的 ext4 上。安装 wrk 4.1.0 及两个 LuaJIT 依赖，未升级软件。原项目与原服务配置未改。测试结束时隔离服务已退出，公网 1316 仍无监听，未启动面向公网的实例。先前的 SSH 阻塞已解除。

云端工作目录 `/home/ubuntu/twbench.nlrbBcXj` 保留约 99 MiB。原项目来自 ZIP。与本地 `73a8311` 工作区逐文件比较，构建输入、测试使用的脚本与首页一致，云端少一个本轮未使用的 run_upload_soak.py。仅在云端私有副本把 run_ab.py 的 Git 元数据查询改为 cloud-zip 和 no-git。用 --baseline-dir . 对同一源码做重复采样，A、B 输入 SHA-256 均为 `5b054b567764ac52d7f98be54f505b9411763848c9475a9dd788af516957b5f3`。没有做优化前后对比。

4 组实验各构建两份 Release，每份通过 12 项路由测试、上传回滚、25 轮同哈希竞态、分享及流水线回归。主实验 SSH 会话最终返回 255，重连后核实云端完成标记及 84 条结果。合计 102 轮性能测量和 12 轮独立 strace 诊断均完整，记录失败数为 0。读场景按 wrk 错误和状态码统计，预检正文。混合场景以完成上传、列表、下载校验和删除为一次事务。

结果目录 `benchmark/results/cloud-loopback-20261217/`，同级 ZIP 为便携归档，受 Git 忽略。summary.csv 记录每组速率和延迟分位的轮间中位数、QPS 范围及峰值 RSS。syscalls.csv 为独立诊断的每操作调用次数。samples.csv 按秒对齐主实验部分时段的数据库进程及整盘数据，含预热、建表等开销，不用于单请求归因。运行目录下有清单、逐轮 runs.jsonl、原始 wrk 或批次文件、构建及回归日志。用 Python 运行 summarize.py 和 samples.py 可重建汇总。

在上述私有副本中依次复测，使用普通账号。MySQL、Redis、Tinyweb 只监听回环地址。若在 Git 仓库中复测，无需改版本元数据。

```bash
python3 benchmark/run_ab.py --baseline-dir . --cases keep close list download unique duplicate mixed --workers 1,4,16 --count 64 --seconds 3 --warmup 1 --rounds 2 --sizes 262144
python3 -u benchmark/run_ab.py --baseline-dir . --cases keep --workers 64,128,256 --rounds 1 --seconds 5 --warmup 1
python3 -u benchmark/run_ab.py --baseline-dir . --mode strace --cases keep list download unique duplicate mixed --workers 4 --rounds 1 --seconds 1 --warmup 1 --count 32 --sizes 262144
python3 -u benchmark/run_ab.py --baseline-dir . --cases unique duplicate mixed --workers 4,16 --rounds 1 --count 512 --sizes 262144
```

普通账号 perf 受限，未降低内核安全设置。未采集火焰图，未执行长时间稳定性测试，未验证标称 100 Mb/s 带宽。不要把同机回环结果换算成公网容量。

关键结果见 [explain.md](explain.md) 最后一节。4 到 16 并发的新文件上传速率提高 4.9%，P99 从 23.67 ms 升至 70.83 ms。下一步优先定位等待时间，先由用户决定。

## 2026-12-17 云端复测准备

用户提供规格为 4 核、8 GB、100 Mb/s，允许安装压测工具、启动独立实例、创建隔离数据库和临时目录、短时占满 CPU 和带宽。仍需等待用户决定是否优化。SSH 用户更正为 `ubuntu`。工作区默认密钥未通过认证。公网 1316 补测在首个图片请求建连时被拒绝，首页 curl 复核退出码 7，没有可计入吞吐量的样本。现场记录见 `benchmark/results/cloud-bandwidth-20261217/one-1.json`。再次测试需将该目录内两个 Python 脚本复制到新目录，从项目根目录执行新目录中的 bandwidth.py。

以下云端回环测试仅在本地加 `--plan` 预览通过，共 84 轮。执行前先核对云端 Git 版本、工作区和依赖。使用普通账号，确认两份构建输入摘要相同后按同版本重复采样解读数据。保留独立实例报告及原始数据。

```bash
python3 benchmark/run_ab.py --baseline HEAD --cases keep close list download unique duplicate mixed --workers 1,4,16 --count 64 --seconds 3 --warmup 1 --rounds 2 --sizes 262144
```

## 2026-12-17 云服务器公网基线

**等待用户决定是否优化。** 此次仅从当前客户端直连 `http://119.45.47.130:1316`，对公开静态资源发送只读 HTTP GET。未改服务器配置、业务代码或数据库。此前 SSH 认证未通过，按用户要求停止登录，仅测公网。此前浏览器 502 的原因仍未确认，本次结果只适用于所测端口、路径和时间段。

本地分支 `my-cloud-drive`，HEAD 为 `73a831194cd6c00aeed2e82696edd2214a810362`。未核实云端程序版本。北京时间 00:07:33 至 00:08:34 完成前四组，随后追加 transfer 组。共 15 轮，1,344 个计时请求全部返回 HTTP 200，每次正文 SHA-256 均与本地 `resources` 对应文件一致。连通性探测另计。

| 场景 | 每轮请求 × 轮数 | 目标发起速率（次/秒） | 实测 QPS | P50（ms） | P95（ms） | P99（ms） |
|---|---:|---:|---:|---:|---:|---:|
| close 首页，串行短连接 | 60 × 3 | 20 | 9.37 | 107.316 | 118.150 | 123.183 |
| keep 首页，1 条长连接 | 100 × 3 | 40 | 22.21 | 41.492 | 53.266 | 63.780 |
| keep4 首页，4 条长连接 | 240 × 3 | 80 | 77.09 | 45.907 | 51.402 | 93.999 |
| css 样式表，1 条长连接 | 8 × 3 | 3 | 3.22 | 154.503 | 267.547 | 267.547 |
| transfer 样式表，1 条长连接 | 40 × 3 | 8 | 6.45 | 155.853 | 210.769 | 291.733 |

- 首页 `/index.html` 为 4,774 字节。短连接共新建 180 次 TCP 连接，建连 P50 为 52.636 ms。单长连接共新建 3 次，首页 P50 比短连接低 61.3%。四连接结果接近客户端设定的 80 次/秒，不能据此推断服务器峰值。
- 样式表 `/css/bootstrap.min.css` 为 121,260 字节。transfer 三轮有效正文速率分别为 6.661、6.256、5.824 Mbps。速率包含客户端限速等待和公网往返，无法确定云主机带宽上限。css 每轮仅 8 个样本，P95 与 P99 均为该轮最大值。
- Python 标准库 `http.client`，每条连接串行请求。前四组按正序、逆序、正序执行，transfer 单独执行。每轮按升序第 ⌈N × 分位数⌉ 个样本计算延迟分位，表中各列取三轮对应指标的中位数。计时从请求开始到读完正文，包含必要的建连时间，不含请求间等待。QPS 以整轮请求数除以整轮耗时，末次响应后无额外限速等待，短轮次可能略高于目标速率。
- 未测登录、上传、下载接口、数据库、服务端 CPU 和内存。若后续需要定位瓶颈，待用户确定方向后，可在相同请求条件下对照云端回环与公网数据并同步采集服务端指标。本轮没有证据将延迟归因于特定代码。

### 数据和复测

本机目录为 `benchmark/results/cloud-20261217/`，同级文件 `cloud-20261217.zip` 为归档。结果目录受 Git 忽略，换机器时需另带压缩包。包内 `manifest.json` 记录前四组的 UTC 时间、参数和两份资源的哈希，追加组参数见 `transfer.py`。两份 CSV 按轮汇总，15 份 JSON 按请求记录。已核对逐轮样本数、序号、状态、正文校验结果、字节数、连接数、QPS 和延迟分位。

复测时先确认目标仍属于本项目且已授权。在相同版本的仓库根目录运行以下命令，使用新目录保留原始数据。若从归档复测，将 src 改为解压后包含两个脚本的目录。

```bash
set -e
src=benchmark/results/cloud-20261217
mkdir -p benchmark/results
out=$(mktemp -d benchmark/results/public-repeat-XXXXXXXX)
cp "$src/public.py" "$src/transfer.py" "$out/"
python3 "$out/public.py" && python3 "$out/transfer.py"
```

## 2026-12-14 初始交接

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

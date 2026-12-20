# Tinyweb 可重复性能测试

从仓库根目录用普通账号运行。默认比较 A（`626ff0f`）与 B（当前工作区，包含未提交的 C++ 改动）。`run_ab.py` 自动构建两个版本、准备隔离服务、检查功能、交替运行负载并生成结果。原有 [run_benchmark.py](run_benchmark.py) 继续用于已部署服务的单版本测试和注册、登录压测。两个入口的样本不要混合。

## 快速开始

使用 Linux、Python 3.12 及以上、Git、CMake 3.17 及以上、支持 C++20 的编译器、MySQL 8 服务端与客户端、Redis 6.2 及以上、wrk。服务器构建依赖 MySQL、hiredis、OpenSSL、Argon2 开发库。采样需要可读的 `/proc` 和可创建回环套接字的环境。无需启动已有的 MySQL、Redis 或网站。不要使用 sudo。

```bash
# 仅预览矩阵，不编译、不联网
python3 benchmark/run_ab.py --plan

# 解析、分组、配对、工作负载和诊断计数的单元测试
python3 -m unittest discover -s benchmark/tests -v

# 10 个场景 × 2 个版本，验证端到端流程
python3 benchmark/run_ab.py --profile smoke

# 临时副本使用 LT，限制下载响应头每次写入 17 字节
TMPDIR=/var/tmp python3 benchmark/check_lt_download.py
```

每次运行会打印独立的 `benchmark/results/<时间戳>-<随机标识>/`。先查看 `report.md` 的状态及完成轮数，再查看 `manifest.json` 和对应日志。非零退出时保留已完成轮次。中断请向主进程发送 Ctrl+C 或 SIGTERM，等待子进程退出。不要用 SIGKILL 中止清理。

## 实验隔离

1. 从 Git 导出基线构建输入，复制当前工作区构建输入。两份源码都在私有临时目录中，使用相同的 Release 参数。两边读取相同的工作区 resources，运行中不要编辑资源文件。清单记录基线提交、工作区 HEAD、两份构建输入和 index.html 的 SHA-256。重现实验时也需要相同的工作区内容，仅有 HEAD 不够。
2. 只替换两个临时副本的 HTTP、MySQL、Redis 端口、数据库测试口令和 HTTP 监听地址，所有端点均在 127.0.0.1。端点匹配不唯一或监听进程身份不符会终止运行。框架没有连接现有服务的参数。
3. 新建一次性 MySQL 数据目录与私有 socket、一次性 Redis 进程。使用 [ab_schema.sql](ab_schema.sql) 建立云盘测试所需的最小表结构，保留文件名和对象哈希唯一约束。MySQL 使用 InnoDB，关闭 binlog，Redis 关闭持久化。每轮仅清空本次新建实例的测试表，重新启动对应版本服务器，使用独立 TINYWEB_ROOT，经 HTTP 注册新账号。不会改动仓库里的连接配置、历史数据或 Git 分支。
4. 两个版本都必须通过完整编译、12 项 FileRouter 测试和 [upload_lifecycle.py](../tests/upload_lifecycle.py)。后者验证同名并发写入的临时文件归属、中断清理和重试、重复上传临时文件释放、新旧对象回滚、25 轮同哈希并发上传删除和最后引用清理。随后检查分享、跨账号访问和静态资源流水线，再校验 0、1、262143、262144、262145、524288 字节的文件、四种有效 Range、416 后同一连接的完整下载，以及对象键、物理摘要、引用数与临时文件残留。业务检查失败时不进入性能采集。
5. 可通过 `TMPDIR` 指定一个绝对路径、可执行文件且可写的磁盘目录。测试目录、MySQL 和对象文件都在该文件系统上。正式测试要固定相同介质，关注临时目录是否为 tmpfs，MySQL socket 路径也要足够短。给系统库、构建、测试对象和诊断文件预留空间。新内容上传每轮最多保留约 `(count + workers) × size` 字节的对象，另有临时和数据库开销。

## 场景与单位

| 场景 | 请求和数据 | 主要观察 |
|---|---|---|
| keep | wrk 持久连接 GET /index.html | 事件唤醒、CPU、静态页 QPS |
| close | 同页面，显式 Connection close | 建连和关闭开销、客户端端口耗尽 |
| list | 已登录用户 GET /file，默认一个文件 | 会话、数据库查询及列表序列化 |
| download | GET /file/seed.bin | sendfile、响应吞吐量 |
| range | 每次读取字节 131072 至 262143 | 206、Content-Range 和 128 KiB 切片 |
| unique | 每个请求更换正文前缀及文件名 | 新对象写入、同步、分片创建 |
| duplicate | 先存一份，最多四个用户上传同内容不同文件名 | 哈希锁、引用计数、去重 |
| mixed | 上传、列表取 ID、下载比对内容、删除 | 每秒完整事务数和整笔事务延迟 |
| slow | 每读 16 KiB 停顿 4 ms，检查完整摘要 | 慢读下的资源占用和写阻塞 |
| slow_upload | 分段发送新内容，每 16 KiB 间隔 4 ms | 流式解析、慢写入和临时文件 |

前五项使用 wrk 按时间运行。wrk 请求前单独检查静态页及相应业务响应，下载比对原文，Range 检查 206、范围和字节。测量阶段统计 wrk 报告的 socket 错误和非 2xx/3xx 响应，不逐包校验正文。后五项使用 Python 线程与持久连接，按固定操作数运行，每个工作线程先做一次预热。新内容预热使用独立前缀。每轮负载结束后再核对对象键、文件 SHA-256、长度、引用数、对象总数及临时文件残留。

mixed 的速率单位是事务/秒，其他为成功请求/秒。wrk 的 MiB/s 包含响应头，批次按成功业务载荷计算，mixed 包含上传和下载两个方向。限速场景有意包含客户端等待时间，适合比较资源占用。CPU 以单核为 100%，采样范围仅为 Tinyweb 进程，另记客户端 CPU。RSS 每 100 ms 采样，可能漏掉瞬时峰值。过短批次的 CPU 时间可能小于系统时钟粒度，此时留空。

### 大目录列表

`--list-rows` 指定 list 场景中一个账号的文件数，范围 1 至 10000，默认为 1。先通过 HTTP 上传 seed.bin，再在本轮隔离库内插入指向同一对象的文件记录并更新引用数。附加文件名含中文与双引号。计时前解析 JSON，逐项核对 ID 降序、文件名和长度。计时后验证引用数、摘要和临时目录。该场景模拟去重后的大目录，未覆盖大量独立对象的随机读取。

```bash
TMPDIR=/var/tmp python3 benchmark/run_ab.py --baseline d4ab867 --profile full \
  --cases list --list-rows 10000 --workers 4,16 --rounds 4 --seconds 3 --warmup 1
```

### 同哈希上传与独立下载

`contention` 需要显式选择，默认矩阵保持 10 项。下例用 56 个上传客户端和 8 个下载客户端比较 HEAD 与当前工作区。若修改前已有未提交代码，使用下文的 `--baseline-dir` 快照。

```bash
TMPDIR=/var/tmp python3 benchmark/run_ab.py --baseline HEAD --profile full \
  --cases contention --workers 56 --downloaders 8 --sizes 262144 --seconds 3 --rounds 4
```

同一账号先上传 seed.bin，每个上传客户端预热一次。随后两组客户端同时开始，在各自的持久连接上连续上传同内容不同文件名或下载并逐字节比较 seed.bin。`--workers` 只计上传，`--downloaders` 默认 4。测量持续 `--seconds`，计入最后一批请求排空的时间。`--count` 和 `--warmup` 不控制该场景。任一请求失败会中断该轮，成功后再验证预置、预热和测量的总引用数、对象内容和临时文件清理。

比较 `upload_qps`、`download_qps` 及各自的 P99。总请求中读写比例随处理速度变化，合并的 QPS 和 CPU/次不能单独证明两类操作都加快。`tmp_peak` 与 `fd_peak` 每 10 ms 采样临时文件数与服务器打开的文件描述符数，可能漏掉瞬时峰值。`clients.json` 逐客户端保存延迟（毫秒），上传客户端在前。

## 正式 A/B

比较代码效率时，两侧使用相同的池配置。默认工作区采用 4 个 I/O 线程、4 个文件线程、4 个数据库任务线程、4 个 MySQL 连接和 2 个 Redis 连接。检查所选基准的 src/main.cpp 和 Pool/threadpool.h，旧版可能将文件线程数绑定到 I/O 线程数、数据库任务线程数绑定到连接数。基准 73a8311 的资源数量与当前默认值相同。

每版启动后会用两个账号分别上传同名但内容不同的文件，交替下载并核对各自的列表。注销第二个账号后，旧会话请求列表应返回 401，第一个账号仍可访问。每轮预热后、计时开始前与结束后，脚本读取隔离实例的 MySQL 全局状态。runs.jsonl 中的 `mysql_statements` 是计时前后 `Com_stmt_prepare`、`Com_stmt_execute`、`Com_stmt_close` 的差值。它们只统计 MySQL 预处理语句，普通文本查询不计入。预热时建立、连接关闭时释放的语句可能不会出现在 prepare 和 close 的计数里。

如果起点包含未提交的源码，先在修改之前保存一份构建输入。以下命令在同一个 Bash 会话执行。快照含本地源码，按私有文件保存。

```bash
before=$(mktemp -d)/before
PYTHONPATH=benchmark python3 -c 'import sys, ab_env; from pathlib import Path; print(ab_env.snapshot(Path(sys.argv[1]), None))' "$before"

# 修改后，以保存的源码作为 A，当前工作区作为 B
python3 benchmark/run_ab.py --baseline-dir "$before" --profile full --cases keep list --workers 8 --rounds 3 --seconds 4 --warmup 1
```

`--baseline-dir` 和 `--baseline` 二选一。只使用可信的本地目录，框架会在复制后运行其中的 CMake 和测试代码。核对 manifest.json 中的 A 摘要是否与快照创建时一致。

默认 smoke 只做一次 A/B，2 并发，读取预热和测量各 1 秒，批次测量 4 次。正式 full 默认 5 组配对，奇数组 A→B，偶数组 B→A。读请求并发 1、32、128，预热 10 秒，测量 60 秒。批次并发 1、4，每批 32 次。可变文件大小默认为 256 KiB 和 8 MiB。完整矩阵耗时较长，建议先预览，再分场景执行。

```bash
python3 benchmark/run_ab.py --profile full --plan
python3 benchmark/run_ab.py --profile full

# 连接规模和饱和点
python3 benchmark/run_ab.py --profile full --cases keep close list --workers 1,16,64,128,256,512,1024

# 1、10、100 MiB 的文件读写
python3 benchmark/run_ab.py --profile full --cases download unique duplicate --sizes 1048576,10485760,104857600 --workers 1,4 --count 32

# 小文件长连接下载，before 为修改前保存的构建输入目录
TMPDIR=/var/tmp python3 benchmark/run_ab.py --baseline-dir "$before" --profile full \
  --cases download --sizes 1,4096 --workers 1,16 --rounds 3 --seconds 2 --warmup 1

# 可选固定速率，要求 PATH 中有 wrk2
python3 benchmark/run_ab.py --profile full --cases keep --workers 64 --rate 5000

# 自定义基线和批次样本量
python3 benchmark/run_ab.py --baseline 626ff0f --profile full --cases mixed --workers 4 --count 400 --rounds 5
```

`--sizes` 按字节传入，单独运行 `download` 时允许 1 字节至 100 MiB。其他组合仍要求 256 KiB 至 100 MiB，以满足固定 Range 和上传批次的要求。小文件测试关注持久连接上连续下载的延迟。默认矩阵不变。

`--workers` 同时作用于选中的读和批次场景，批次的 count 至少等于并发度。检查 ulimit、临时端口、CPU 负载和磁盘空间后再提高并发。较小批次的 P99 只代表少量样本的上尾，正式分析请增加样本量。固定速率需先用闭环测量估算容量，选取两个版本都能达到的请求速率，再比较相同负载下的延迟。核对实际成功率和实际 QPS 是否达到目标。

## 独立诊断

```bash
python3 benchmark/run_ab.py --mode strace --cases keep download unique
python3 benchmark/run_ab.py --mode stat --cases keep --workers 16 --seconds 10
python3 benchmark/run_ab.py --mode record --cases download --workers 8 --seconds 10
```

- strace 作为服务的父进程启动，跟踪服务线程。按测量窗口过滤调用入口，将 eventfd 和普通 read/write 分开，原始临时跟踪随测试目录释放。每轮调用总数及每成功操作调用数写入 runs.jsonl。窗口边界可能有少量在途请求。限制读场景预热与正式采集时间之和不超过 30 秒。
- stat 记录 CPU 周期、指令、缓存未命中、任务时钟和上下文切换。record 保留 perf.data 与热点报告 hotspots.txt。需要内核支持并授予当前用户采样权限，工具不可用时检查 diagnostic.log。框架不修改系统权限。
- 所有诊断轮独立存储，不合入正常吞吐对照。观察磁盘等待可在另一终端运行 `iostat -xz 1`，结合测试时间核对设备是否饱和。

## 结果判读与复核

- `manifest.json` 记录测试参数、输入版本、运行平台与状态。构建和门禁证据为 `build-{A,B}.log` 和 `gate-{A,B}.log`。
- `runs.jsonl` 每轮一行。各轮目录保留 wrk 输出或批次原始样本。批次每行样本按序号、毫秒、错误字符串排列。失败请求不计入成功延迟。请求错误或数据不一致会中止后续轮次。
- `mixed` 的 `batch.stages.json` 按事务序号保存上传、列表查找、下载比对、删除四段毫秒数，失败项为 `null`。每笔四段之和等于该笔总延迟。报告中的 `stage_*_mean_ms` 先取每轮平均值，再取各轮中位数。四段均包含客户端处理、网络和排队时间，不能单独据此推算线程等待。预热数据另存为 `warmup.stages.json`，不参与汇总。重建旧报告时缺少分段文件的组只汇总原有指标。
- `summary.csv` 按场景、字节数、并发和指标汇总 A/B 中位数、最小值、最大值、区间重叠与变化百分比。只比较完整、无错误的配对。基线为零时无百分比。报告重建命令为 `python3 benchmark/run_ab.py --report benchmark/results/<本轮目录>`。
- 先确认状态为 complete、无错误且 CPU 和磁盘环境可比。关注每次成功操作消耗的 CPU 毫秒、P95/P99、RSS 和吞吐量。区间重叠或不足 3 组配对时不下收益结论。单机回环下客户端、数据库与服务器争用资源，客户端饱和时不要将结果解释为服务器上限。

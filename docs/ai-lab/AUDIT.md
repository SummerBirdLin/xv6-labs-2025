# AI-Lab 审计材料索引

被审计对象：`ai-lab` 分支（基于 `lock` 分支的 Lab 6 实现）
审计范围：实验设计、内核改造、压测方法、数据采集、报告结论
材料整理日期：2026-12-12

---

## 1. 一句话结论（供审计方对照检验）

在 QEMU（4 核 / 128MB / virtio-blk）上，把 xv6 的全局 LRU 块缓存替换为
S3-FIFO / SIEVE 后，**循环扫描负载（W3）的命中率从 0% 提升到 54.3%**，
与 S3-FIFO 论文预测的 55.69% 接近；**RAG 混合负载（W1）磁盘读下降 28%**。
**但锁竞争指标（W4 的 lock_tas）在本实验条件下不可用**，不构成任何结论。

---

## 2. 材料清单

| 材料 | 路径 | 用途 |
|---|---|---|
| 实验方案（原始） | `xv6 AI-Lab 实验方案调研设计.pdf` | 审计的对照基准 |
| 实验报告 | `docs/ai-lab/ai-lab-report.pdf` (7 页) | 被审计结论 |
| 报告源码 | `docs/ai-lab/ai-lab-report.tex` | 逐句核对 |
| 汇报 PPT | `docs/ai-lab/slides.pdf` (5 页) | 3 分钟汇报内容 |
| PPT 源码 | `docs/ai-lab/slides.tex` | 逐句核对 |
| 原始数据 | `docs/ai-lab/results/*-r[0-4].json` (20 份) | 每轮原始计数 |
| 聚合数据 | `docs/ai-lab/results/summary.json` | 5 轮中位数 |
| 压测驱动 | `docs/ai-lab/sweep.py` | 复现全部数据 |
| 单轮驱动 | `docs/ai-lab/run_bench.py` | 手工复现单轮 |
| 绘图脚本 | `docs/ai-lab/plot.py` | 由 summary.json 生成图 |
| 代码量统计 | `docs/ai-lab/loc_stats.sh` | AI 占比依据 |
| 内核改造 | `kernel/bio.c` | 主要改动（+590 行） |
| 压测程序 | `user/cachebench.c` | 四组负载（+285 行） |
| 探针系统调用 | `kernel/sysproc.c` | bcachestats/cacheopen 等 |
| 回归日志 | `docs/ai-lab/logs/usertests-*.log` | 三策略 usertests -q 记录 |

---

## 3. 可复核的关键数字

### 3.1 主结果（5 轮中位数，来自 summary.json）

| 负载 | LRU | SIEVE | S3-FIFO 10% | S3-FIFO 20% |
|---|---|---|---|---|
| W1 RAG 混合 命中率 | 54.8% | 65.4% | **67.7%** | 65.7% |
| W2 KVCache 命中率 | 36.2% | **54.9%** | 54.4% | 51.9% |
| W3 循环扫描 命中率 | 0.0% | 0.0% | **54.3%** | 52.8% |
| W4 四核 命中率 | **82.8%** | 82.6% | 81.3% | 83.0% |
| W1 磁盘读 | 1355 | 1037 | **969** | 1028 |
| W3 磁盘读 | 720 | 720 | **329** | 340 |

### 3.2 复现命令

```sh
git checkout ai-lab
python3 docs/ai-lab/sweep.py 5      # 约 40 分钟，重建全部结果
python3 docs/ai-lab/plot.py         # 重新生成三张图
cd docs/ai-lab && xelatex ai-lab-report.tex && xelatex ai-lab-report.tex
```

### 3.3 数据自洽性检查（已执行，全部通过）

- 每轮满足 `hits + misses == ops`（4 策略 × 4 负载 × 5 轮全部成立）
- W1/W2/W3 在单策略内逐轮完全一致（确定性）
- W4 逐轮抖动（多核），故取中位数

---

## 4. 设计层面的可审计点

| 设计选择 | 理由 | 可能的质疑 |
|---|---|---|
| 用 `bcacheread()` 按块号读，而非 `read()` | xv6 无 lseek，Zipf 随机访问无法用顺序 read 表达 | 是否为压测开小灶？——它最终仍走 `bread()/brelse()` 原始路径，见 3.5 节说明 |
| 块地址在 `cacheopen()` 时预解析 | 避免 `bmap()` 每次访问附带读间接块，污染计数 | 是否绕过了真实 I/O 路径？——只绕过元数据查找，数据块仍走 buffer cache |
| 数据文件烘焙进 fs.img | 运行时写 230 块需数分钟同步 log commit | 是否改变了被测系统？——只影响初始化耗时，不影响压测路径 |
| `BCACHE_POLICY` 编译期开关 | 同一份源码、同一构建产物流程 | 单次构建只含一种策略，是否公平？——是，避免运行期分支污染 |
| 四组负载各 5 轮 | 中位数抗噪 | 5 轮是否足够？——W1-3 零方差，W4 方差大已在报告中声明 |

---

## 5. 已知薄弱点（主动披露，请审计方重点核查）

1. **锁竞争结论现为方向性断言，非精确倍数**。修复 S3-FIFO 后重测，中位数为
   LRU 1257、SIEVE 482、S3-FIFO(10%) 9925、S3-FIFO(20%) 4232，方向稳定
   （S3-FIFO 临界区更长），但轮间极差仍达 1836--57384，故报告中只断言方向、
   不给倍数。机制：所有桶共用同一把全局 `bcache.lock`，且 S3-FIFO 的 miss
   路径持锁扫描 Small/Main 与幽灵队列。

2. **W4 命中率差异不显著**（82.1%–83.2%），不构成策略优劣证据；报告中未据此
   宣称任何胜出。

3. **W2 与 W3 的 SIEVE/S3-FIFO 排序相反**：W2 SIEVE 略优（54.9% vs 54.5%），
   W3 S3-FIFO 大幅优（54.3% vs 0%）。报告已按负载类型分别陈述，未做总体排名。

4. **AI 代码占比为人工判断**。前六次实验 10%、本次 75% 均非工具自动统计，
   依据是开发过程与提交记录，`loc_stats.sh` 只能给出代码行数（740/1050 行），
   不能给出“哪一行由谁生成”。

5. **报告中的 55.69% 来自方案 PDF 的预研离散事件仿真**，非 S3-FIFO 论文原文
   结论（原论文评估的是 14 个数据集、6594 条生产轨迹）。报告已注明这一归属，
   复核时不应把它当作论文的 6594 条轨迹结论。

6. **QEMU 版本与宿主机负载未固定**。所有数据在 x86/ARM 宿主机的同一会话中采集
   （宿主为 aarch64，7 核），未做跨机器复现。

---

## 6. 关键代码位置（供逐行审计）

| 内容 | 位置 |
|---|---|
| 策略开关与常量 | `kernel/bio.c:26-52` |
| 哈希桶实现 | `kernel/bio.c` `bhashidx/bhash_insert/bhash_remove/bhash_lookup` |
| LRU 淘汰 | `kernel/bio.c` `lru_alloc()` |
| SIEVE 淘汰 | `kernel/bio.c` `sieve_alloc()` |
| S3-FIFO 淘汰与幽灵队列 | `kernel/bio.c` `s3fifo_*` / `ghost_*` |
| 三处“复用前摘旧桶”修复 | `kernel/bio.c` 三个 alloc 函数内 |
| 探针统计 | `kernel/bio.c` `bcache_stat_copyout()` 等 |
| 按块读系统调用 | `kernel/sysproc.c` `sys_bcacheread()` |
| 四组负载 | `user/cachebench.c` `w1()..w4()` |
| 校验和防作弊 | `user/cachebench.c` `blk_word()` / `verify()` |

---

## 7. 审计建议顺序

1. 先读方案 PDF 第 3 节（方案 A 详细设计），确认“预期结果”
2. 对照本索引第 5 节，核查哪些预期**没有**被实现或**被证伪**
3. 用 `sweep.py` 重跑一轮，核对 summary.json 是否可复现
4. 抽查 `kernel/bio.c` 三个策略的淘汰路径是否满足 Pin/槽位守恒/锁内不阻塞
5. 检查 `cachebench.c` 的校验和是否真的能拦住“返回错误数据换命中率”

# sched_tag

源码级的调度标签 API + 一个轻量库 `libsched_tag.a`。

## 标签语义

`struct sched_hint` 一共 5 个标签字段：

| 标签 | state | magic | 调度器用途 |
| --- | --- | --- | --- |
| `compute_dense` | `SCHED_TAG_COMPUTE_INT` / `FLOAT` / `SIMD` / `CTRL` 的 bitmask | 无 | SMT 配对：compute 掩码不相交的任务适合作同核兄弟线程 |
| `memory_dense` | `SCHED_TAG_MEMORY_READ_MOSTLY` / `WRITE_HEAVY` (+ `GLOBAL`) | 热点页集合 hash 或跨进程对象 id | 共享热点靠近；写密集时避免跨 LLC |
| `atomic_dense` | `SCHED_TAG_ATOMIC_DENSE` (+ `GLOBAL`) | 原子变量集合的 exact set hash | 原子密集任务按集合 key 共置 |
| `unshared` | `SCHED_TAG_UNSHARED_HELD` / `WAIT` (+ `GLOBAL`) | 当前唯一 lock 的 key | 按 lock key 统计 waiter；当 waiter 比 holder 和下一个可运行候选都更值得运行时，dispatch 时保持 holder 运行 |
| `handoff` | `SCHED_TAG_HANDOFF_ACTIVE` (+ `GLOBAL`) | 当前同步交接对象的 key | 一侧 blocked 时把 waker/wakee 放在同一 CPU，类似 WF_SYNC 同步唤醒 |

`unshared` / `atomic` / `handoff` 的 magic 是 **exact key**：只有 key 完全相等，才表示同一个 lock / 集合 / 交接对象。`memory_dense` 的 magic 分两种 scope：

- local：进程内热点页的 exact set hash（`addr >> 12`）；
- global：跨进程共享对象的 exact identity。

magic 的具体编码由库负责，普通用法不需要自己构造。

## Scope：可选的自动恢复

setter 是直接写入，标签会一直保持到 clear 或覆盖。**不需要嵌套/恢复时，不要用 begin/end：**

```c
sched_tag_handoff_set(&q);   /* 直接生效 */
...
sched_tag_handoff_clear();
```

需要自动恢复时再用 scope：

```c
struct sched_tag_scope s = sched_tag_begin();

sched_tag_handoff_set(&q);
sched_tag_memory_set(buf, SCHED_TAG_MEMORY_WRITE_HEAVY);

sched_tag_end(&s);           /* 恢复 begin 之前的状态 */
```

嵌套时内层 `end` 恢复外层状态：

```c
struct sched_tag_scope outer = sched_tag_begin();
sched_tag_compute_set(SCHED_TAG_COMPUTE_FLOAT);

{
    struct sched_tag_scope inner = sched_tag_begin();
    sched_tag_handoff_set(&q);
    ...
    sched_tag_end(&inner);
}
/* compute 仍是 FLOAT，handoff 已恢复成外层状态 */
sched_tag_end(&outer);
```

`begin` 只保存 payload，不设置任何标签；`end` 恢复整个 payload。scope 的恢复是 best-effort 的普通 store，内核可能采样到瞬时混合状态，hint 不是同步原语。

## API

### Setters

mask 参数使用命名 typedef（底层仍是 `uint8_t`，兼容 C/C++ 的按位或）：

- `sched_tag_compute_mask_t`：`SCHED_TAG_COMPUTE_INT | FLOAT | SIMD | CTRL`
- `sched_tag_memory_mode_t`：`SCHED_TAG_MEMORY_READ_MOSTLY` / `WRITE_HEAVY` 二选一，`_id` 内部加 `GLOBAL`
- `sched_tag_unshared_role_t`：`SCHED_TAG_UNSHARED_HELD` / `WAIT` 二选一，`_id` 内部加 `GLOBAL`

有效位宏分别是 `SCHED_TAG_COMPUTE_MASK_ALL`、`SCHED_TAG_MEMORY_MODE_ALL`、`SCHED_TAG_UNSHARED_ROLE_ALL`。所有 setter 拒绝未知位和互斥组合（返回 `false` 且不修改 slot）；传 `0` 表示清除。

```c
sched_tag_compute_set(mask);

sched_tag_unshared_set(lock, SCHED_TAG_UNSHARED_HELD);
sched_tag_unshared_set(lock, SCHED_TAG_UNSHARED_WAIT);
sched_tag_unshared_set_id(gid, SCHED_TAG_UNSHARED_HELD);

sched_tag_atomic_set(var);
sched_tag_atomic_set_id(gid);

sched_tag_memory_set(page, mode);
sched_tag_memory_set_id(gid, mode);

sched_tag_handoff_set(obj);
sched_tag_handoff_set_id(gid);
```

### Adders

多地址/多变量的集合在 seed setter 之后追加：

```c
/* atomic 集合：先把第一个变量设为 seed，再追加其余变量 */
sched_tag_atomic_set(&counter_a);
sched_tag_atomic_add(&counter_b);

/* 空集合：seed 传 NULL，再追加 */
sched_tag_atomic_set(NULL);
sched_tag_atomic_add(&counter_a);
sched_tag_atomic_add(&counter_b);

/* memory local：第一页作为 seed，再追加其它页 */
sched_tag_memory_set(page_a, SCHED_TAG_MEMORY_WRITE_HEAVY);
sched_tag_memory_add(page_b);
```

- `sched_tag_atomic_add(var)` / `sched_tag_atomic_add_id(id)`
- `sched_tag_memory_add(addr)` / `sched_tag_memory_add_id(id)`
- seed 的 key 已经计入集合，同一个 key 不要再 `add`（会 XOR 抵消）。

### Clearers

```c
sched_tag_compute_set(SCHED_TAG_COMPUTE_NONE);
sched_tag_unshared_clear();
sched_tag_atomic_clear();
sched_tag_memory_clear();
sched_tag_handoff_clear();
sched_tag_clear_all();
```

### Readers

```c
uint8_t state = sched_tag_get(HANDOFF);

bool same = sched_tag_test_magic(HANDOFF, &q);
bool same_id = sched_tag_test_magic_id(HANDOFF, gid);
bool same_key = sched_tag_test_key(ATOMIC_DENSE, expected_set_hash);
```

`*_add()` / `*_clear()` 返回 `bool`：`true` 表示确实改动了 tag payload；`false` 表示机制不可用、key 为空、标签未激活或 local/global scope 不匹配。它**不**表示调度器一定会采样到。

## 使用示例

```c
#include "sched_tag.h"

void process_data(void)
{
    int lock = 0;
    int counter_a = 0, counter_b = 0;
    int handoff_obj = 0;
    char local_hot[4096] __attribute__((aligned(4096)));
    uint64_t shm_id = sched_tag_global_id(1, 1234); /* st_dev, st_ino */

    /* unshared：当前 lock */
    /* 等锁时标记 WAIT，拿到锁后切到 HELD，释放后清空 */
    sched_tag_unshared_set(&lock, SCHED_TAG_UNSHARED_WAIT);
    pthread_mutex_lock(&lock);
    sched_tag_unshared_set(&lock, SCHED_TAG_UNSHARED_HELD);
    critical_section();
    pthread_mutex_unlock(&lock);
    sched_tag_unshared_set(&lock, SCHED_TAG_UNSHARED_NONE);

    /* memory：当前热点页 + 读写模式 */
    struct sched_tag_scope m = sched_tag_begin();
    sched_tag_memory_set(local_hot, SCHED_TAG_MEMORY_WRITE_HEAVY);
    memory_dense_region();
    sched_tag_end(&m);

    /* atomic：当前原子变量集合 */
    sched_tag_atomic_set(&counter_a);
    sched_tag_atomic_add(&counter_b);
    lock_free_region();
    sched_tag_atomic_clear();

    /* handoff：当前同步交接对象；不需要恢复时直接 set/clear */
    sched_tag_handoff_set(&handoff_obj);
    recv(handoff_obj);
    sched_tag_handoff_clear();

    /* global 入口：用 gid 指定跨进程对象 */
    sched_tag_memory_set_id(shm_id, SCHED_TAG_MEMORY_WRITE_HEAVY);
    shared_memory_region();
    sched_tag_memory_clear();

    sched_tag_handoff_set_id(shm_id);
    recv_shared(shm_id);
    sched_tag_handoff_clear();
}
```

编译并链接：

```bash
cc -Iinclude -I/path/to/kernel/usr/include your.c libsched_tag.a -o your
```

所有带 magic 的标签都有 `_id` 变体，用于跨进程 global identity；local 使用地址/对象指针。`_id` 的第一个参数是已经算好的 64-bit 静态 key；从裸整数 id 出发时用 `sched_tag_key_id(id)`，从 `(st_dev, st_ino)` 出发时用 `sched_tag_global_id(dev, ino)`。

## 语义细节

### `atomic_dense`

- 集合必须**完全相同**才触发共置优化；
- 部分重叠（A: `{x}`，B: `{x,y}`）是不同集合 key，不做 overlap 匹配；
- 用 `sched_tag_atomic_set()` 设 seed，再用 `sched_tag_atomic_add()` 追加；
- 需要作用域恢复时，把 `atomic_set/add` 放进 `sched_tag_begin/end`。

### `memory_dense`

- `SCHED_TAG_MEMORY_NONE` 表示当前不在 memory-dense 阶段；
- `READ_MOSTLY`：写可以忽略，副本可以跨 LLC 分散，利用并行读；
- `WRITE_HEAVY`：有实质性的写，优先同核 / SMT，其次同 LLC，避免跨 LLC 的 coherence 开销；
- local：`sched_tag_memory_set(&page, state)` 以第一个热点页作为 seed，后续用 `sched_tag_memory_add(&addr)` 追加；
- global：`sched_tag_memory_set_id(gid, state)`，要求同一个 inode 的共享对象；global region 里 `sched_tag_memory_add()` 返回 `false` 并被忽略，`sched_tag_memory_add_id()` 继续追加更多 id；
- `sched_tag_memory_set(NULL, state)` 可以从空集合开始，之后再用 `sched_tag_memory_add()` 添加；
- 有多个共享对象时，只提供当前阶段最主要、最能区分的那个。

### `unshared`

- `HELD` 和 `WAIT` 是互斥角色：
  - `HELD`：当前线程持有锁，正在临界区里；
  - `WAIT`：当前线程在尝试获取锁，可能阻塞。
- 传入 `HELD | WAIT` 或未知位时，setter 返回 `false`，不修改 slot；
- `SCHED_TAG_UNSHARED_NONE` 清空 tag；
- 推荐用法：

```c
sched_tag_unshared_set(&m, SCHED_TAG_UNSHARED_WAIT);
pthread_mutex_lock(&m);
sched_tag_unshared_set(&m, SCHED_TAG_UNSHARED_HELD);
critical_section();
pthread_mutex_unlock(&m);
sched_tag_unshared_set(&m, SCHED_TAG_UNSHARED_NONE);
```

- 调度器只在 `WAIT` 任务真正阻塞（sleep）时记录其 vtime，取最小值 `min_vtime`；
- 当 CPU 当前任务是 `HELD` holder 时，`dispatch()` 会比较 `min_vtime`、holder vtime 和下一个 per-CPU/node DSQ 候选：
  - waiter 更值得运行 → 补 holder 的 slice，让 `balance_one()` 设置 `BAL_KEEP` 继续运行 holder；
  - 有比 waiter 更值得运行的可运行候选 → 不 keep，让候选正常抢占；
- 没有固定次数上限：每次 dispatch 都会重新判断；
- `--no-unshared-slice-fallback` 可关闭这个 dispatch-time keep（用于 A/B）。

### `handoff`

- 两侧都调用 `sched_tag_handoff_set(&obj)` / `sched_tag_handoff_set_id(gid)`，使用同一个 magic；唤醒事件本身区分 waker 和 wakee；
- `handoff_magic` 是当前同步交接对象的 key；pipe、queue、socket、channel、ring buffer、futex、eventfd 都可以；
- 交接对象必须在两侧具有相同的 key；同进程可用指针，跨进程用 `_id` / 静态 id；
- handoff 要求**严格交接**：waker 唤醒后应尽快让出 CPU，不应和 wakee 长时间并行。如果有明显的 producer/consumer overlap，那是 pipeline，不要标 handoff；
- 广播唤醒同一个对象上的多个任务时，不要把所有 wakee 都堆到同一个 CPU；用 runnable/blocked 计数决定。

> Hints are sampled at scheduling hooks. A hint is only observed if it is active
> at a hook. Short userspace-only regions may never be observed. Hints are
> advisory and must not be used for correctness.

## 编译与测试

```bash
make
make check KERNEL_HEADERS=/path/to/kernel/include/uapi
make bench KERNEL_HEADERS=/path/to/kernel/include/uapi
```

产物：`libsched_tag.a`。

# sched_tag

源码级的调度标签 API + 一个轻量库 `libsched_tag.a`。

## 标签语义

`struct sched_hint` 一共 5 个标签字段，按携带的信息量从少到多分两类：

- **仅带状态的标签**：只有 state byte
- **带附加信息的标签**：state byte + 一个或多个 magic key

### 1. 仅带状态的标签

| 标签           | state 值                                                 | 调度器用途                                                     |
| -------------- | -------------------------------------------------------- | -------------------------------------------------------------- |
| `compute_dense` | `SCHED_HINT_COMPUTE_INT` / `FLOAT` / `SIMD` / `CTRL` 的 bitmask | SMT 配对：compute 掩码不相交的任务适合作同核兄弟线程           |

这个标签只写 state byte，没有附加信息；可以用 `sched_tag_compute_begin()` / `sched_tag_compute_end()` 做作用域嵌套，也可以用 `sched_tag_set()` 直接设置。

### 2. 带附加信息的标签

这些标签同时有 **state byte** 和 **附加 magic key**：state 表示当前是否 active，magic 用于标识具体的 lock / 集合 / 交接对象 / 热点区域。

| 标签           | state 值                                            | 附加信息（magic key）         | 写入方式                 | 调度器用途                                  |
| -------------- | --------------------------------------------------- | ----------------------------- | ------------------------ | ------------------------------------------- |
| `memory_dense` | `SCHED_HINT_MEMORY_READ_MOSTLY` / `WRITE_HEAVY` (+ `SCHED_HINT_MEMORY_GLOBAL`) | `memory_magic` | `memory_begin(page, state)` / `memory_begin_id(id, state)` | 共享热点靠近，写密集时避免跨 LLC |
| `unshared`     | `SCHED_HINT_UNSHARED_HELD` / `NONE`                      | 当前唯一 lock 的 key          | 覆盖 + token 恢复        | 按 lock key 统计 waiter，决定是否扩展时间片 |
| `atomic_dense` | `SCHED_HINT_ATOMIC_DENSE` / `NONE`                       | 原子变量集合的 exact set hash | XOR 累加 + clear/restore | 原子密集任务按集合 key 共置                 |
| `handoff`     | `SCHED_HINT_HANDOFF_NONE` / `ACTIVE` (+ `GLOBAL`) | 当前同步交接对象的 key | begin/end + token 恢复 | 一侧 blocked 时把 waker/wakee 放在同一 CPU，类似 WF_SYNC 同步唤醒；避免跨核唤醒并保持对象 cache-hot |

`unshared` / `atomic` / `handoff` 的 magic 都是 **exact key**：只有 key 完全相等，才表示同一个 lock / 集合 / 交接对象。`memory_dense` 的 magic 分两种 scope：

- local：进程内热点页的 exact set hash（`addr >> 12`）；
- global：跨进程共享对象的 exact identity。

magic 的具体编码由库负责，普通用法不需要自己构造；不同标签的编码和比较方式不同，调度器侧按标签分别处理。

- 嵌套通过各自的 tag token（`sched_tag_compute` / `memory` / `atomic` / `unshared` / `handoff`）保存/恢复外层状态

#### `atomic_dense` 的集合语义

- 集合必须**完全相同**才触发共置优化
- 部分重叠（A: `{x}`，B: `{x,y}`）是不同集合 key，不做 overlap 匹配
- 多变量集合用 `atomic_begin(&first)` + `atomic_add(&rest...)` + `atomic_end()`
- `begin` 的 key 已经计入集合，同一个 key 不要再 `add`（会 XOR 抵消）；需要从空集合开始时传 `NULL` / `0`

#### `handoff`

- 两侧都调用 `sched_tag_handoff_begin(&obj)`，使用同一个 magic；唤醒事件本身区分 waker 和 wakee
- `handoff_magic` 是当前同步交接对象的 key；pipe、queue、socket、channel、ring buffer、futex、eventfd 都可以
- 交接对象必须在两侧具有相同的 key；同进程可用指针，跨进程用 `_id` / 静态 id
- 调度器在唤醒事件上匹配 waker/wakee 的 magic；对侧确实 blocked 时，可以把这对任务放在同一个 CPU，类似 WF_SYNC 同步唤醒，避免跨核唤醒并保持对象 cache-hot
- 广播唤醒同一个对象上的多个任务时，不要把所有 wakee 都堆到同一个 CPU；用 runnable/blocked 计数决定

#### `memory_dense`

- 只在 memory-dense 阶段设置；`SCHED_HINT_MEMORY_NONE` 表示当前不在该阶段。
- `READ_MOSTLY`：写可以忽略，副本可以跨 LLC 分散，利用并行读。
- `WRITE_HEAVY`：有实质性的写，优先同核 / SMT，其次同 LLC，避免跨 LLC 的 coherence 开销。
- local：`memory_begin(&page, state)` 以第一个热点页作为 seed，后续用 `memory_add(&addr)` 追加；库按 `addr >> 12` 做 exact set hash；同一个 page 不要重复 add，重复会 XOR 抵消。
- global：`memory_begin_id(gid, state)`，要求同一个 inode 的共享对象；global region 里 `memory_add()` 返回 `false` 并被忽略，`memory_add_id()` 继续追加更多 id。
- 传 `memory_begin(NULL, state)` 可以从空集合开始，之后再用 `memory_add()` 添加。
- 有多个共享对象时，只提供当前阶段最主要、最能区分的那个。

> Hints are sampled at scheduling hooks. A hint is only observed if it is active
> at a hook. Short userspace-only regions may never be observed. Hints are
> advisory and must not be used for correctness.

## 编译

```bash
make
# 或者指定内核 UAPI 头路径
make KERNEL_HEADERS=/path/to/kernel/usr/include
```

产物：`libsched_tag.a`。

## API 约定

- 所有带 magic 的 `*_begin()` 都把 key 放在第一个参数，tag 自己的 state 放在 key 后面：
  `memory_begin(&page, state)`、`memory_begin_id(gid, state)`、
  `unshared_begin(&lock)`、`atomic_begin(&var)`、
  `handoff_begin(&handoff)`。
- `_id` 变体用 64-bit 静态 key 替代指针；第一个参数仍然是 key。
- 集合型标签（memory / atomic）的 `*_begin` key 是集合的第一个元素，后续用 `*_add` 追加；传 `NULL` / `0` 表示从空集合开始。
- `*_add()` / `*_clear()` 返回 `bool`：`true` 表示确实改动了 tag payload；`false` 表示机制不可用、key 为空、标签未激活或 local/global scope 不匹配。它**不**表示调度器一定会采样到。
- `sched_tag_set()` 也返回 `bool`：`true` 表示写入路径成功（机制可用）；`false` 表示机制不可用或 type/key 组合无效。它不比较“值是否真的变化”。

## 使用

```c
#include "sched_tag.h"

void process_data(void) {
    struct sched_tag_unshared ut;
    struct sched_tag_memory mt;
    struct sched_tag_atomic at;
    struct sched_tag_handoff dt;
    int lock = 0;
    int counter_a = 0, counter_b = 0;
    int handoff_obj = 0;
    int local_hot = 0;
    uint64_t shm_id = sched_tag_global_id(1, 1234); /* st_dev, st_ino */

    /* unshared：当前 lock，嵌套安全 */
    ut = sched_tag_unshared_begin(&lock);
    critical_section();
    sched_tag_unshared_end(&ut);

    /* memory local：当前热点页 + 读写模式 */
    mt = sched_tag_memory_begin(&local_hot, SCHED_HINT_MEMORY_WRITE_HEAVY);
    memory_dense_region();
    sched_tag_memory_end(&mt);

    /* memory global：当前共享对象 */
    mt = sched_tag_memory_begin_id(shm_id, SCHED_HINT_MEMORY_WRITE_HEAVY);
    shared_memory_region();
    sched_tag_memory_end(&mt);

    /* atomic：当前原子变量集合 key，begin 的 key 是集合第一个元素 */
    at = sched_tag_atomic_begin(&counter_a);
    sched_tag_atomic_add(&counter_b);
    lock_free_region();
    sched_tag_atomic_end(&at);

    /* 空集合：传 NULL / 0，再用 atomic_add 追加 */
    at = sched_tag_atomic_begin(NULL);
    sched_tag_atomic_add(&counter_a);
    sched_tag_atomic_add(&counter_b);
    sched_tag_atomic_end(&at);

    /* handoff：当前同步交接对象 */
    dt = sched_tag_handoff_begin(&handoff_obj);
    recv(handoff_obj);
    sched_tag_handoff_end(&dt);

    /* global 入口：用 gid 指定跨进程对象 */
    at = sched_tag_atomic_begin_id(shm_id);
    sched_tag_atomic_end(&at);
    ut = sched_tag_unshared_begin_id(shm_id);
    sched_tag_unshared_end(&ut);
    dt = sched_tag_handoff_begin_id(shm_id);
    sched_tag_handoff_end(&dt);

    /* 跨进程 / 静态 id */
    ut = sched_tag_unshared_begin_id(0xDEADBEEF12345678ULL);
    critical_section();
    sched_tag_unshared_end(&ut);
}
```

编译并链接：

```bash
cc -Iinclude -I/path/to/kernel/usr/include your.c libsched_tag.a -o your
```

所有带 magic 的标签（`memory` / `unshared` / `atomic` / `handoff`）都有 `_id` 变体，用于跨进程 global identity；local 使用地址/对象指针。`_id` 的第一个参数是已经算好的 64-bit 静态 key；从裸整数 id 出发时用 `sched_tag_key_id(id)`，从 `(st_dev, st_ino)` 出发时用 `sched_tag_global_id(dev, ino)`。

## 兼容接口 `sched_tag_set()`

`sched_tag_set()` 保留给旧代码和简单场景。它**不保存/恢复外层状态**，所以嵌套区域仍应使用 `*_begin` / `*_end`。它返回 `bool`：`true` 表示写入路径成功，`false` 表示机制不可用或 type/key 组合无效。

### 2 / 3 参数形式

```c
/* 只写 state byte，不带 magic */
sched_tag_set(TYPE, value);

/* 写 state + key（C11 用 _Generic 自动区分指针和整数） */
sched_tag_set(TYPE, value, &object);    /* local pointer key */
sched_tag_set(TYPE, value, 0xDEADBEEF); /* global gid */
```

- unshared / atomic / handoff：指针是 local key，整数是 global gid
- memory：指针是 local 单页，整数是 global gid
- global 也可以用 `*_begin_id()` 做 scoped region
- `value = 0` 时，对应 magic 会被清 0

### 每种标签的语义

```c
/* 非作用域标签：只有 state */
sched_tag_set(COMPUTE_DENSE, SCHED_HINT_COMPUTE_INT);
sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_READ_MOSTLY);
sched_tag_set(COMPUTE_DENSE, SCHED_HINT_COMPUTE_NONE); /* 清空 */

/* memory local：单页 / 静态 identity */
sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_WRITE_HEAVY, &local_hot);
sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_WRITE_HEAVY, 0x1234ULL);
sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_NONE);

/* memory global */
sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_WRITE_HEAVY, shm_id);

/* unshared：当前 lock 的 exact key */
sched_tag_set(UNSHARED, SCHED_HINT_UNSHARED_HELD, &lock);
/* ... critical section ... */
sched_tag_set(UNSHARED, SCHED_HINT_UNSHARED_NONE); /* state 和 magic 一起清 */

/* global lock */
sched_tag_set(UNSHARED, SCHED_HINT_UNSHARED_HELD, gid);

/* handoff：当前同步交接对象 */
sched_tag_set(HANDOFF, SCHED_HINT_HANDOFF_ACTIVE, &handoff_obj);
sched_tag_set(HANDOFF, SCHED_HINT_HANDOFF_NONE);

/* global handoff */
sched_tag_set(HANDOFF, SCHED_HINT_HANDOFF_ACTIVE, gid);

/* atomic：只适合单变量集合 */
sched_tag_set(ATOMIC_DENSE, SCHED_HINT_ATOMIC_DENSE, &counter);
sched_tag_set(ATOMIC_DENSE, SCHED_HINT_ATOMIC_NONE);
```

多变量 atomic 集合不要连续调用三次 `sched_tag_set(..., &var)`，否则后一个会覆盖前一个；请使用：

```c
struct sched_tag_atomic t = sched_tag_atomic_begin(&counter_a);
sched_tag_atomic_add(&counter_b);
/* ... */
sched_tag_atomic_end(&t);
```

C++ 下 `sched_tag_set` 是重载函数；C11 下用 `_Generic` 区分 `&object` 和整数 gid。C99 及更早版本没有自动区分，三参数形式会按指针处理；global 请使用 `sched_tag_set()` 或 `sched_tag_*_begin_id()`。

## 读取

```c
uint8_t state = sched_tag_get(UNSHARED);

/* exact key 比较；只有 key 相等才视为同一个对象 */
bool same = sched_tag_test_magic(UNSHARED, &lock);

/* 多变量 atomic 集合：比较完整 set hash */
bool same_set = sched_tag_test_key(ATOMIC_DENSE, expected_set_hash);
```

## 测试

```bash
make check
# 或指定头路径
make check KERNEL_HEADERS=/path/to/kernel/usr/include
```

`test/reader_tokens.c` 用 fake slot 验证 token 嵌套、exact key、memory locality key、
atomic set hash、handoff 和兼容 setter，不需要支持 `PR_SET_SCHED_HINT` 的内核。

## 分支

- `master`：源码 API + 库 + token API 测试
- `deprecated/pass`：旧的插桩工具链 / SchedQL / JSON 快照

# test/

`reader_tokens.c` 是纯用户态 tag API 单元测试：

- 用 fake slot 提供 `__sched_hint_ptr` / `__sched_tag_process_salt` /
  `__sched_hint_register`
- 不需要支持 `PR_SET_SCHED_HINT` 的内核
- 覆盖：
  - compute set / overwrite / clear / 未知位拒绝
  - unshared HELD/WAIT role / 互斥与未知 role 拒绝 / clear
  - memory set / add / `_id` / clear / 空集合 seed / 未知位与双模式拒绝
  - atomic set / add / `_id` / clear / exact set hash
  - handoff set / `_id` / NULL / clear
  - scope 嵌套 save/restore
  - scope 内 `atomic_add` / `memory_add` 的恢复
  - scope 内 clear 后恢复外层状态
  - `sched_tag_get()` / `sched_tag_test_*()` readers
  - `sched_tag_clear_all()`

`bench_scope.c` 是纯用户态微基准，对比：

- 直接 `set`（不进入 scope）
- scope `begin + set + end`（1/3/5 个标签）
- 空循环基线

运行：

```bash
make check KERNEL_HEADERS=/path/to/kernel/include/uapi
make bench KERNEL_HEADERS=/path/to/kernel/include/uapi
# 或者
cc -std=c11 -Iinclude -I/path/to/kernel/include/uapi \
   test/reader_tokens.c -o test/reader_tokens
./test/reader_tokens
```

旧的插桩工具链读者测试、SchedQL 测试和 JSON 配置测试保存在
`deprecated/pass` 分支。

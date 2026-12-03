# Cove 接入交接

本文给"要把 Cove 接进 Android App 的人"看。内容分三块：现在到哪一步、引擎的确切契约、以及接入时怎么做与哪些坑。

> 结论先行：**Cove 引擎本身已在真机验证可用**（免 root 跑 Alpine、`apk add jq`、来宾 root）；**但它还没有接进任何 App**。本文的"接入步骤"是未执行的设计，不是已完成的改动。

---

## 1. 当前状态

| 项 | 状态 | 证据 |
| --- | --- | --- |
| 引擎可运行（Termux） | ✅ 已验证 | 真机 `seccomp/SIGSYS round-trip OK` |
| 跑完整 Alpine + 装包 | ✅ 已验证 | `apk add jq` 全新安装 18 packages，`ALPINE APK PASS` |
| 来宾 root（`--root-id`） | ✅ 已验证 | `uid=0(root)`；`mode 000` 文件可读（`dac-override=PASS`）且事后 mode 回滚为 `0` |
| 性能 vs PRoot `-0` | ✅ 单设备数据 | 2.44× / 2.79× / 5.41×（见 §6.3，不可推广） |
| 接进 App | ❌ 未开始 | 目标仓库当时 0 处 `cove` 引用，执行链路全是 PRoot |

---

## 2. 引擎形态

Cove 是**一个静态可执行文件**，不是 `.so` 库。

- 启动方式：`execve(cove-linux, argv)`，它自己装载 guest ELF 并 `SIGSYS` 回调接管系统调用。
- 不需要 ptrace，因此没有 PRoot 那种"每条 syscall 停两次"的开销。
- 它会**替换自身进程映像**去跑 guest，所以：**guest 的退出码 = 进程退出码**，stdout 只有 guest 的输出。

---

## 3. CLI 契约（唯一对外接口）

```
cove-linux --check
cove-linux --root ROOTFS [--root-id] [--bind HOST:GUEST]... [--cwd DIR] -- COMMAND [ARGS...]
cove-linux --help
```

### 3.1 参数

| 参数 | 语义 | 约束 |
| --- | --- | --- |
| `--root ROOTFS` | 宿主上 rootfs 的绝对路径 | 必填；必须是本进程可读的私有目录 |
| `--root-id` / `-0` | 模拟 Linux 来宾 root（uid/gid 0） | 不改变宿主的 UID/GID 或权限；非 Android root |
| `--bind HOST:GUEST` | 把宿主路径映射进来宾命名空间 | 可重复，最多 8 个；两侧都必须绝对路径 |
| `--cwd DIR` | 来宾初始工作目录 | 默认 `/`；必须是绝对路径 |
| `--` | 其后全部是 guest 命令 | 必填，且至少一个参数 |
| `--check` | 自检 seccomp/SIGSYS 通路 | 成功 exit 0；失败 exit 125 |

### 3.2 退出码

| 码 | 含义 |
| --- | --- |
| guest 的码 | 原样透传（进程被 guest 接管） |
| `0` | `--check` / `--help` 成功 |
| `125` | 引擎自身失败（配置非法、rootfs 打不开、ELF 装载失败、`--check` 失败） |

### 3.3 输出流

- **stdout**：只有 guest 的 stdout。
- **stderr**：引擎的全部诊断，**包括 `--check` 成功时那行 `cove-linux: seccomp/SIGSYS round-trip OK`**。

> 接入时不要把 `--check` 的成功行当 stdout 解析，它走 stderr。

### 3.4 运行前提

1. rootfs 位于 App 私有目录（不是 `/sdcard`：那里会丢可执行位和软链接）。
2. Cove 二进制本身有可执行权限。
3. 进程能装 seccomp 过滤器并收到 `SIGSYS`（`--check` 就是验这个）。
4. 需要 `/dev/null`：加 `--bind /dev/null:/dev/null`（引擎不会映射整个 `/dev`）。

---

## 4. 从 PRoot 迁移

现行 App 用的是 PRoot，参数语义对照如下：

| PRoot | Cove | 说明 |
| --- | --- | --- |
| `-r ROOTFS` | `--root ROOTFS` | 直接对应 |
| `-0` | `--root-id` | 直接对应 |
| `-b HOST` | `--bind HOST:HOST` | PRoot 允许省略 guest 侧，Cove 要求显式写全 |
| `-b HOST:GUEST` | `--bind HOST:GUEST` | 直接对应 |
| `-w DIR` | `--cwd DIR` | 直接对应 |
| `--link2symlink` | 无 | 这是给不支持硬链接的文件系统的补丁；Cove 走真实 `linkat` |
| `--kill-on-exit` | 无 | Cove 不 fork 守护进程，无需该开关 |
| `-v` / `-q` | 无 | Cove 没有日志级别，诊断固定走 stderr |

参数拼装有一份**可执行参考实现**：`tools/cove-invocation.sh`（POSIX sh，自带 12 条表驱动自测，`sh tools/cove-invocation.sh --self-test`）。App 侧用 Kotlin 重写时，照它逐条对齐即可。

如果不想改 App 的参数拼装代码，直接用 **PRoot 兼容前端** `tools/cove-proot-args.sh`：它吃 PRoot 那套 `-r/-b/-w/-0`，吐出等价的 Cove argv。App 只要把启动的可执行文件从 `libproot.so` 换成 `libcove.so`（配 `COVE_BIN`），参数构造一行不用动。

```sh
sh tools/cove-proot-args.sh -r /data/.../rootfs -0 -b /dev/null -w /work -- /bin/sh -c 'echo hi'
```

支持 `-r/--rootfs`、`-b/--bind`、`-w/--cwd`、`-0`；`--link2symlink`、`--kill-on-exit`、`-v`、`-q` 作为无操作接受；**其它未知参数直接报错退出 2，不会静默丢弃**。自测：`sh tools/cove-proot-args.sh --self-test`（15 条）。

---

## 5. 接入步骤（尚未执行）

### 步骤 0：先过门禁，不要先写业务

在 App 进程里 exec Cove 跑 `--check`，必须看到 stderr 出现 `round-trip OK` 且退出码 `0`。

用门禁脚本把结论变成机器可读的一行，避免"看起来跑通了"：

```sh
sh tools/cove-gate.sh /data/app/.../lib/arm64-v8a/libcove.so
# COVE_GATE=PASS                     -> exit 0，可以继续
# COVE_GATE=FAIL rc=125 reason=...   -> exit 1，停止接入
```

它同时校验退出码和那行文本：**静默返回 0 也会被判 FAIL**（防假阳性）。

**这是整条路线的前提**：Cove 依赖 `prctl(PR_SET_NO_NEW_PRIVS)` + seccomp + `SIGSYS` 递送。Termux 里成立，**但 App 的 `untrusted_app` SELinux 域是否允许，未验证**。若此步失败，Cove 方案不成立（退回 ptrace 就失去性能优势），此时应停止而不是继续包装。

### 步骤 1：打包

- 放 `lib/arm64-v8a/libcove.so`（借 `nativeLibraryDir` 天然拿到可执行位），或 assets 复制到 `filesDir` 后 `chmod 0500`。
- 不建议放 `/data/local/tmp`：多设备上不可执行。
- 本仓库直接出这个布局：`sh tools/package_for_app.sh` → `out/android-app/lib/arm64-v8a/libcove.so`（会校验它确实是 AArch64 ELF 并补上执行位）。

### 步骤 2：启动

按后台进程起，而不是 in-process：

- 构造 argv（见 §3 / 参考脚本），`ProcessBuilder` 起进程。
- 读 stdout/stderr 分别处理（不要合并后再解析，见 §3.3）。
- 退出码即 guest 退出码，`125` 单独判为引擎错误。
- 需要中断时对**子进程**发信号；Cove 不做 `kill-on-exit` 守护。

最小启动配方（Kotlin 侧照抄即可）：

```kotlin
val argv = listOf(binary, "--root-id", "--root", rootfs,
                  "--bind", "/dev/null:/dev/null",
                  "--cwd", "/work", "--", "/bin/sh", "-c", script)
val process = ProcessBuilder(argv)
    .redirectErrorStream(false)
    .start()
// stdout = guest 输出；stderr = 引擎诊断；waitFor() = guest 退出码
```

`binary` 取 `context.applicationInfo.nativeLibraryDir + "/libcove.so"`。

### 步骤 3：环境

- **DNS**：guest 的 `/etc/resolv.conf` 需要由宿主写入（Android 的 `net.dns*` 属性，或 Termux 式 `$PREFIX/etc/resolv.conf`）。不写则 `apk`/`curl` 解析失败。
  本仓库有现成工具：`sh tools/cove-env.sh --rootfs ROOTFS --dns "1.1.1.1 2606:4700:4700::1111"`，它会校验每个地址、拒绝替换软链形式的 `resolv.conf`，并输出 `COVE_BIND=/dev/null:/dev/null`。
- **`/dev/null`**：`--bind /dev/null:/dev/null`，否则重定向到 `/dev/null` 的脚本会失败。
- 需要 `/proc`、`/sys` 时按需 `--bind`，但注意把宿主系统目录绑进来会削弱隔离感——Cove 本身**不是沙箱**。

### 步骤 4：模式开关

新增一个执行模式（PRoot 与 Cove 并存），先灰度、可一键回退。不要直接替换现有 PRoot 路径。

改动量可以压到很小：App 保留现有 PRoot 参数构造，只把"启动哪个可执行文件"做成配置项，参数交给 `tools/cove-proot-args.sh` 的等价逻辑翻译（或直接嵌这段翻译）。PRoot 与 Cove 的差异只在这层适配，业务代码不用感知。

---

## 6. 风险与边界

### 6.1 必须真机验证的未知项

1. **App 域下 seccomp/SIGSYS 是否可用**（最高风险，见步骤 0）。
2. **从 `filesDir` 直接 exec 是否被设备策略允许**（不同厂商差异；优先用 `nativeLibraryDir`）。
3. 多进程/多线程并发调用时，来宾 root 的临时提权窗口是否可接受（见 6.2）。

### 6.2 来宾 root 的实现边界

`--root-id` 只对 **App 自己拥有的 inode** 做 DAC 绕行：单次 syscall 内临时补 owner 位，返回 guest 前恢复原 mode。

- 提权窗口内（微秒级、单 syscall），**同进程其它线程理论上可观察到 mode 变化**。
- 外来的属主、只读挂载、SELinux 拒绝 → 不提升，保留原错误（fail closed）。
- 不模拟：真实 setuid 提权、capability xattr、immutable/只读文件系统。这些一律失败，不会假装成功。

### 6.3 性能数字怎么读

单设备、单 PRoot 构建（`aicode-beta-f3090c7b`）的合成负载数据：

| 负载 | Cove | PRoot | 倍数 |
| --- | --- | --- | --- |
| 路径解析（64 次读） | 17,317 µs | 42,253 µs | 2.44× |
| 进程创建（8 次 `sh -c`） | 21,816 µs | 60,903 µs | 2.79× |
| `newfstatat`（512 次） | 23,692 µs | 128,247 µs | 5.41× |

即使取 Cove 最差一轮比 PRoot 最好一轮，三项仍全部更快。但这是**微基准**，不等于"所有程序都快 2~5 倍"，也不能推广到其它设备或其它 PRoot 构建。

---

## 7. 故障排查

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `--check` 报 `round-trip unavailable (errno 38)` | 外层已有一个 seccomp 沙箱（如 PRoot 套娃），或内核/策略不支持 | 不要在另一个 PRoot 里跑；在真实 App/Termux 进程里跑 |
| `command preparation failed ... (errno 13)` | rootfs 里的路径解析被拒，常见于**用 root 身份解包**：文件属主 `root:root`、SELinux 标签不匹配，普通身份读不了软链 | 用普通用户身份解到私有目录 |
| `proot error: '/bin/sh' not found`（对照时） | 同上，另一个引擎同样解析不了软链 | 同上 |
| 脚本读文件时莫名其妙非零退出 | 夹具/脚本文件缺末尾换行 | 用 `od -c` 确认；本仓库构建期已有断言拦截 |
| 装包阶段无输出或挂住 | guest 未配 DNS | 写 `resolv.conf` |

---

## 8. 产物与构建

| 产物 | 说明 |
| --- | --- |
| `out/cove-linux-arm64-alpine-apk.tar.gz` | 真机验收包：`setup.sh` 拉官方 Alpine 并校验 SHA-256，`apk-smoke.sh` 跑完整装包链路 |
| `out/cove-linux-arm64-bench.tar.gz` | 同机对比包：内置取自 AiCode APK 的 PRoot 二进制，`sh bench.sh ./proot` |
| `out/cove-linux-arm64-shell.tar.gz` | 原生 shell kit（bench 包的上游） |

构建与验证：

```sh
python3 -B build.py --test        # 全套回归（容器内 21 项因外层 PRoot 无法递送 SIGSYS 而 skip）
python3 -B build.py --alpine-kit  # 重打验收包
python3 -B build.py --shell-kit   # 重打 shell kit
sh tools/make_bench_kit.sh        # 在 shell kit 上叠加 PRoot 库，生成对比包
sh tools/cove-invocation.sh --self-test   # 校验 argv 拼装契约
sh tools/cove-proot-args.sh --self-test   # 校验 PRoot → Cove 参数翻译
sh tools/cove-env.sh --self-test          # 校验 resolv.conf 写入与地址校验
sh tools/package_for_app.sh --self-test   # 校验 APK 内 libcove.so 布局
sh tools/cove-gate.sh <libcove.so>        # App 环境下的 seccomp/SIGSYS 门禁
sh tools/dac_matrix.sh src feature        # 来宾 root DAC 正向探针
```

容器内跑 `build.py --test` 时，guest 端到端用例会 skip——这是环境限制，不代表真机结果。

---

## 9. 明确不承诺

- **不是安全沙箱**：不做隔离，别用它跑不信任代码。
- **不追求完整发行版兼容**：`init`、服务管理、内核模块、部分包脚本不在范围内。
- **不等价于 PRoot 全部选项**：无 `--link2symlink`、`--kill-on-exit` 等；更不等价于 Android root。

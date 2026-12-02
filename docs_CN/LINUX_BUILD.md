# Linux 构建与验证指南

本文面向 Linux 桌面版 Ripes：先说明从源码构建的方法，再记录本机重新编译的配置与验证结果。所有命令默认从仓库根目录执行；涉及安装、下载的步骤仅在缺少相应工具时执行。

> 当前源码要求 **C++20 和 Qt 6.8 及以上版本**，需要 Core、Widgets、Svg、Charts；启用测试还需要 Qt Test。不要用旧版 README 中的 Qt 5 配置。本次使用 Qt 6.9.3，与 `.github/workflows/linux-release.yml` 一致。

## 1. 准备工具与 Qt

### 1.1 系统依赖

Ubuntu / Debian 系发行版可参考以下命令安装编译工具、Python 虚拟环境及常用 Qt 桌面依赖。其他发行版请使用对应包管理器。

```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential git curl cmake python3-venv \
  libgl1-mesa-dev libegl1-mesa-dev libxkbcommon-x11-0 libpulse-dev \
  libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-render-util0 \
  libxcb-xinerama0 libxcb-composite0 libxcb-cursor0
```

本文使用 **GNU Make**，不依赖 Ninja。若选用 Ninja，另行安装 `ninja-build`，并为它使用新的构建目录。

顶层 CMake 声明的最低版本为 3.13，但 Qt 和第三方依赖也有自己的要求；本次实际验证的是 **CMake 3.31.10**。建议使用该版本复现，不要仅根据顶层最低版本推断整套依赖兼容性，也不要未经验证直接切换到 CMake 4。

### 1.2 用户目录安装（已有合适版本可跳过）

系统 Qt 版本不够新时，可通过 `aqtinstall` 安装独立 Qt，不覆盖系统版本：

```bash
python3 -m venv "$HOME/.local/share/ripes-build-tools"
TOOLS="$HOME/.local/share/ripes-build-tools"
"$TOOLS/bin/python" -m pip install 'cmake==3.31.10' aqtinstall
"$TOOLS/bin/python" -m aqt install-qt \
  linux desktop 6.9.3 linux_gcc_64 -m qtcharts \
  -O "$HOME/.local/share/ripes-qt"
```

如果 `venv` 缺少 `ensurepip`，安装 `python3-venv`；若已有 `virtualenv`，也可使用 `python3 -m virtualenv` 创建环境。不要直接向系统 Python 安装包。

设置工具路径并检查 Qt 模块：

```bash
export QT_ROOT="$HOME/.local/share/ripes-qt/6.9.3/gcc_64"
export CMAKE="$HOME/.local/share/ripes-build-tools/bin/cmake"

"$CMAKE" --version
"$QT_ROOT/bin/qmake" -query QT_VERSION
for module in Qt6 Qt6Svg Qt6Charts Qt6Test; do
  test -f "$QT_ROOT/lib/cmake/$module/${module}Config.cmake" || exit 1
done
```

如果使用系统或其他路径的工具，把 `CMAKE` 改为 `cmake`，把 `QT_ROOT` 改为实际 Qt 安装前缀。下载失败时先检查网络和代理；仅在确认现有代理不可用时，对单条下载命令使用 `env -u http_proxy -u https_proxy -u HTTP_PROXY -u HTTPS_PROXY`，不要全局清除代理配置。

## 2. 准备源码与第三方依赖

首次克隆：

```bash
git clone --recursive <仓库地址> Ripes
cd Ripes
```

已有正常的 Git 子模块检出可执行：

```bash
git submodule update --init --recursive
git submodule status
```

实际构建入口是 `external/CMakeLists.txt`：

- VSRTL 通过 `add_subdirectory` 使用 `external/VSRTL`。
- cereal、Signals、magic_enum 由 VSRTL 的 FetchContent 获取。
- libelfin、ELFIO 由 Ripes 的 FetchContent 获取；不是仅靠顶层 `git submodule update` 就能准备好所有依赖。
- libelfin 还依赖其 `external/cpp-mmaplib` 子模块。

依赖固定版本如下；升级时应以当前 CMake 文件和 Git 记录为准：

| 依赖 | 版本 / 提交 |
| --- | --- |
| VSRTL | `8497dd14fe80e57efcff4c424a9a3b6363d93eb7` |
| cereal | `v1.3.2` |
| Signals | `17881fb92ec314bb43549cc2cc8acfac24916f91` |
| magic_enum | `v0.9.7` |
| libelfin | `c06ecb09c0d2145091119d15b911c54d2d378ea7` |
| ELFIO | `79fcd11595d0793dec593e9072e36c7923c57c1a` |
| cpp-mmaplib（上述 libelfin 记录的子模块提交） | `c517af7593b81dd6e2b84ee8b846df8c5a445860` |

网络正常时直接进入下一节，CMake 会获取 FetchContent 依赖。若需要避免 Git 克隆，见第 4 节的固定版本归档方案。

## 3. 常规配置与编译

使用独立构建目录。本次特意新建 `build-linux-rebuild`，保留原来的 `build-linux` 和旧产物，避免把增量结果误当作重新编译结果。

```bash
"$CMAKE" -S . -B build-linux-rebuild -G 'Unix Makefiles' \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$QT_ROOT" \
  -DRIPES_BUILD_TESTS=ON \
  -DRIPES_WITH_QPROCESS=ON

"$CMAKE" --build build-linux-rebuild --parallel 16
```

根据可用内存调整并行度，不建议在共享服务器上直接使用 `$(nproc)` 启动所有核心。`RIPES_BUILD_TESTS` 默认关闭，此处显式开启；`RIPES_WITH_QPROCESS` 默认开启。Verilator 处理器不是普通桌面构建的必要条件，本次保持关闭。

主要产物：

```text
build-linux-rebuild/Ripes
build-linux-rebuild/test/tst_assembler
build-linux-rebuild/test/tst_expreval
build-linux-rebuild/test/tst_riscv
build-linux-rebuild/test/tst_cosimulate
build-linux-rebuild/test/tst_reverse
build-linux-rebuild/test/tst_stall
```

切换生成器、编译器或 Qt 版本时使用新的构建目录，不要在同一目录混用 Ninja 与 Make 缓存。

## 4. 固定版本归档与本地依赖覆盖

### 4.1 何时需要

本次旧缓存存在两个失效点：`CMAKE_MAKE_PROGRAM` 指向已经不存在的 `/usr/bin/ninja`；五个 `FETCHCONTENT_SOURCE_DIR_*` 指向已清理的 `/tmp/ripes-deps`。因此改用 GNU Make，在新构建目录中保存依赖源码，不再依赖 `/tmp`。

本机 `external/VSRTL` 已有源码但没有子模块 `.git` 元数据，`git submodule status` 前的 `-` 不能单独证明源码目录为空。本次保留该目录直接构建，没有执行删除或覆盖。需要恢复 VSRTL 时，优先正常检出子模块；不要直接 `rm -rf external/VSRTL`，以免删除本地修改。

### 4.2 下载依赖归档

以下是与本次版本一致的归档恢复命令，只对尚未存在的目标目录操作。需要能访问 `codeload.github.com`。依赖目录放在构建目录内；清理整个构建目录时它们也会被清理。

```bash
DEPS="$PWD/build-linux-rebuild/dependency-sources"
mkdir -p "$DEPS"

fetch_source() (
  set -eu
  name="$1"; repo="$2"; ref="$3"
  dest="$DEPS/$name"
  if [ -e "$dest" ]; then
    echo "已存在，请先检查完整性和版本：$dest" >&2
    exit 1
  fi
  archive="$DEPS/$name.tar.gz"
  curl --fail --location --connect-timeout 15 --max-time 120 \
    "https://codeload.github.com/$repo/tar.gz/$ref" -o "$archive"
  tar -tzf "$archive" >/dev/null
  mkdir -p "$dest"
  tar -xzf "$archive" -C "$dest" --strip-components=1
)

fetch_source cereal USCiLab/cereal v1.3.2
fetch_source signals pbhogan/Signals 17881fb92ec314bb43549cc2cc8acfac24916f91
fetch_source magic-enum Neargye/magic_enum v0.9.7
fetch_source libelfin mortbopet/libelfin c06ecb09c0d2145091119d15b911c54d2d378ea7
fetch_source elfio serge1/ELFIO 79fcd11595d0793dec593e9072e36c7923c57c1a
fetch_source cpp-mmaplib yhirose/cpp-mmaplib c517af7593b81dd6e2b84ee8b846df8c5a445860

# libelfin 归档只包含空的子模块目录，不包含 mmaplib.h。
mkdir -p "$DEPS/libelfin/external/cpp-mmaplib"
cp -a "$DEPS/cpp-mmaplib/." "$DEPS/libelfin/external/cpp-mmaplib/"
test -f "$DEPS/libelfin/external/cpp-mmaplib/mmaplib.h"
```

归档方式不带 Git 元数据，不能用 `git submodule status` 验证其提交。应保留版本和来源记录，后续不要把本地覆盖目录误当成自动随 CMake 更新的依赖。

### 4.3 带本地源码覆盖的配置

准备好上述源码后，用以下配置替代第 3 节的配置命令。这也是本次重新编译使用的选项：

```bash
DEPS="$PWD/build-linux-rebuild/dependency-sources"
"$CMAKE" -S . -B build-linux-rebuild -G 'Unix Makefiles' \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$QT_ROOT" \
  -DRIPES_BUILD_TESTS=ON \
  -DRIPES_WITH_QPROCESS=ON \
  -DFETCHCONTENT_SOURCE_DIR_CEREAL="$DEPS/cereal" \
  -DFETCHCONTENT_SOURCE_DIR_SIGNALS="$DEPS/signals" \
  -DFETCHCONTENT_SOURCE_DIR_MAGIC-ENUM="$DEPS/magic-enum" \
  -DFETCHCONTENT_SOURCE_DIR_LIBELFIN="$DEPS/libelfin" \
  -DFETCHCONTENT_SOURCE_DIR_ELFIO="$DEPS/elfio"

"$CMAKE" --build build-linux-rebuild --parallel 16
```

这些绝对路径会写入 CMake 缓存。移动或删除依赖目录后，需要重新配置，不能直接沿用旧缓存。

## 5. 测试与运行

### 5.1 设置运行环境

CLI 也创建 `QApplication`，无显示服务器时同样需要选择 Qt 平台插件。

```bash
ROOT="$PWD"
BUILD="$ROOT/build-linux-rebuild"
export PATH="$QT_ROOT/bin:$PATH"
export LD_LIBRARY_PATH="$QT_ROOT/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_QPA_PLATFORM=offscreen

# 隔离验证配置，避免改写日常 GUI 设置。
export XDG_CONFIG_HOME="$BUILD/verification-config"
export XDG_CACHE_HOME="$BUILD/verification-cache"
mkdir -p "$BUILD/verification-logs" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME"
```

### 5.2 直接运行六个 Qt Test 程序

`test/CMakeLists.txt` 虽然调用了 `add_test`，但顶层没有 `enable_testing()`，本次 `ctest -N` 显示 **Total Tests: 0**。这不表示测试已经通过，应直接运行测试程序：

```bash
(
  # 部分 ecall 测试会创建 ./test.txt，放在构建目录避免污染源码。
  cd "$BUILD" || exit 1
  failed=0
  for name in tst_assembler tst_expreval tst_riscv \
    tst_cosimulate tst_reverse tst_stall; do
    if timeout 300s "./test/$name" \
      -o "$BUILD/verification-logs/$name.txt,txt"; then
      echo "$name: PASS"
    else
      echo "$name: FAIL" >&2
      failed=1
    fi
  done
  exit "$failed"
)
```

查看各日志的 `Totals:`，同时检查退出码；不要只打印退出码却忽略失败。300 秒是保护性上限，低性能机器可能需要增加。

### 5.3 CLI 冒烟测试

```bash
"$BUILD/Ripes" --mode cli \
  --src "$ROOT/examples/assembly/factorial.s" \
  -t asm --proc RV32_5S --isaexts M,C \
  --cycles --iret --cpi --ipc --runinfo --json \
  --output "$BUILD/cli-smoke.json"

python3 -m json.tool "$BUILD/cli-smoke.json"
```

除进程返回码外，还应确认输出包含 `Program exited with code: 0`，且 JSON 中的处理器、指令数和周期数符合预期。无效 CLI 参数不一定导致非零退出码，因此单独检查 `$?` 不足以验证 CLI 功能。

### 5.4 GUI 启动检查

```bash
QT_QPA_PLATFORM=offscreen timeout 10s "$BUILD/Ripes"
echo "$?"
```

预期返回码为 `124`，表示程序未立即退出，由 `timeout` 终止。结合日志排除崩溃或插件错误；这只是离屏启动检查，**不能替代真实桌面的窗口显示、交互和渲染验证**。

在有图形会话且桌面依赖完整的机器上运行：

```bash
# 仅取消本次测试设置的离屏平台选择。
unset QT_QPA_PLATFORM
"$BUILD/Ripes"
```

## 6. 本次重新编译记录

验证日期：**2026-12-02**；主仓库提交：`6a12049`。保留原有工作区修改，没有修改应用源码或构建脚本。

| 项目 | 本次配置 |
| --- | --- |
| 操作系统 | Ubuntu 22.04.4 LTS，x86_64 |
| 编译器 | GCC 11.4.0 |
| CMake | 3.31.10，用户目录安装 |
| 生成器 | Unix Makefiles；GNU Make 4.3 |
| Qt | 6.9.3，`~/.local/share/ripes-qt/6.9.3/gcc_64` |
| 配置 | Release，C++20，测试与 QProcess 开启，Verilator 关闭 |
| 并行度 | 16 |
| 依赖 | 保留已有 VSRTL 源码；其余五项及 cpp-mmaplib 恢复为固定版本归档源码 |
| 新构建目录 | `build-linux-rebuild`，未复用旧对象文件；环境检测到 ccache |
| 主程序 | `build-linux-rebuild/Ripes`，64 位 Linux ELF；`ldd` 未报告缺失链接库 |

验证结果：

| 检查 | 结果 |
| --- | --- |
| `tst_assembler` | 23 passed，0 failed，0 skipped |
| `tst_expreval` | 3 passed，0 failed，0 skipped |
| `tst_riscv` | 14 passed，0 failed，0 skipped |
| `tst_cosimulate` | 7 passed，0 failed，0 skipped |
| `tst_reverse` | 4 passed，0 failed，0 skipped |
| `tst_stall` | 5 passed，0 failed，0 skipped |
| CLI factorial | 返回码 0，输出 `Program exited with code: 0`；125 条退休指令、189 周期、CPI 1.512、IPC 约 0.6614 |
| GUI offscreen | 存活至 10 秒超时，返回码 124；日志仅出现 `propagateSizeHints()` 不受支持的提示 |

六个测试程序均返回 0，Qt Test 汇总共 56 项通过（包含初始化 / 清理项），无失败、无跳过。本次首次验证从仓库根目录运行，ecall 测试生成了 `test.txt`，验证后已清理；上文命令改在构建目录运行以避免这一副作用。

本次日志位于 `build-linux-rebuild/configure.log`、`build-linux-rebuild/build.log` 和 `build-linux-rebuild/verification-logs/`。这些是本地生成文件，不纳入版本控制。

## 7. 日常重新构建与常见问题

已配置好的目录可以直接增量构建：

```bash
"$CMAKE" --build build-linux-rebuild --parallel 16
```

需要重新编译所有构建目标而保留配置和本地依赖时：

```bash
"$CMAKE" --build build-linux-rebuild --clean-first --parallel 16
```

不要为了清理缓存而删除 `src` 或 `external`。本指南把归档依赖放在构建目录内，删除整个目录前应决定是否保留它们。

| 现象 | 原因与处理 |
| --- | --- |
| 找不到 Qt6，或版本不满足 6.8 | 将 `CMAKE_PREFIX_PATH` 指向实际 Qt 安装前缀，不是 `bin` 目录；检查缓存是否仍指向旧 Qt |
| 找不到 Qt6Charts / Qt6Svg / Qt6Test | 补齐对应模块；Test 只在启用测试时要求 |
| `CMAKE_MAKE_PROGRAM` 指向不存在的 Ninja | 安装 Ninja，或像本次一样在新目录选用 Unix Makefiles；不要混用生成器缓存 |
| FetchContent 本地目录不存在 | 检查 `FETCHCONTENT_SOURCE_DIR_*`；恢复固定版本源码或移除失效覆盖后重新配置 |
| `external/cpp-mmaplib/mmaplib.h` 不存在 | 初始化 libelfin 子模块，或恢复该子模块固定提交；libelfin 主归档不包含其内容 |
| `Could NOT find WrapVulkanHeaders` | 本次为非致命配置提示，未阻止构建及离屏验证；不等于所有 Vulkan 场景都可用 |
| 第三方 CMake 弃用 / policy 警告 | 本次 CMake 3.31.10 下未阻止生成和构建；未来版本可能需要更新第三方构建脚本 |
| `Clock skew detected` | 本次共享文件系统出现该警告；检查客户端与存储服务器时钟及文件时间戳。退出码为 0 不足以消除增量判断风险，需结合测试并在同步后重新构建 |
| X11 `xcb` 插件提示缺少 `libxcb-cursor.so.0` | 安装 `libxcb-cursor0`；用 `ldd "$QT_ROOT/plugins/platforms/libqxcb.so"` 检查其他缺失项。`ldd Ripes` 本身不能检查插件的全部依赖 |
| 无显示服务器时 CLI 或测试报平台插件错误 | 设置 `QT_QPA_PLATFORM=offscreen`；有问题时使用 `QT_DEBUG_PLUGINS=1` 查看插件加载过程 |
| `ctest` 显示没有测试 | 当前顶层缺少 `enable_testing()`；按第 5 节直接运行六个测试程序 |

本机仍缺少 `libxcb-cursor.so.0`，因此没有把真实 X11 桌面启动记为已验证。本次不生成 AppImage，也不包含可选 Verilator 处理器构建或外部 RISC-V C 编译器配置。

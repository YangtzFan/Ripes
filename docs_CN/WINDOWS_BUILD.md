# Windows 本机构建实录

本文记录 2026-12-03 在 Windows 11 x64 上对源码提交 `45d1bc4` 的构建与验证。此次沿用已安装的 Qt 6.9.3，从新的 `build-windows` 目录配置并编译。下文也保留首次安装 Qt 的步骤。命令在 Ripes 仓库根目录的 PowerShell 中执行，也就是包含 `CMakeLists.txt`、`src` 和 `docs_CN` 的目录。工具装在其他位置时，请调整 `$VSRoot` 和 `$QtRoot`。

## 1. 最终结果

- Release 主程序 `build-windows/Release/Ripes.exe` 已构建并部署 Qt 运行库，主程序大小为 6.51 MiB。
- 6 个 Qt Test 程序均返回 0，Qt Test 共报告 57 项通过。
- `RV32_5S` 运行阶乘示例得到 5040，新增的 `RV32_3S` 运行 RV32I 冒烟程序得到 43。
- GUI 在 Windows 桌面会话中创建了标题为 `Ripes` 的主窗口，5 秒后仍在运行。
- 配置和编译日志分别位于 `build-windows/configure.log` 与 `build-windows/build.log`。测试、部署和 CLI 输出位于 `build-windows/verification-logs`。构建目录受现有 `build*` 规则忽略。

本机原有 `D:\Python\anaconda3\Library` 中的 Qt 5.15.2 没有删除。它属于 Anaconda 环境的一部分，直接删除会破坏依赖 Qt 的 Python 包，而且 Qt 5 也不能替代本工程要求的 Qt 6.8+。新版本采用独立目录安装，二者不会互相覆盖。

当前这台机器已经完成 Qt 安装、CMake 配置和 Release 构建。日常修改代码后直接执行第 12 节的“后续增量构建”即可；只有 Qt 目录被删除、换电脑或重装开发环境时，才需要重新执行安装章节。第一次操作时建议一次只执行一个代码块，看到该步骤的成功标志后再继续，避免多条错误叠在一起。

## 2. 构建工具与实测版本

第一次接触 C++ 工程时，最容易混淆的是这些工具的分工：

- **源代码**是仓库里的 `.cpp` 和 `.h` 文件，人可以阅读，但 Windows 不能直接运行。
- **MSVC** 是 Visual Studio 附带的 C/C++ 编译器和链接器。编译器把每个源文件变成机器代码，链接器再把机器代码和库组合成 `.exe`。安装 Visual Studio IDE 的主要目的之一，就是取得这套工具和 Windows SDK；构建时不要求一直打开 IDE。
- **Qt** 是 Ripes 使用的 C++ 库。窗口、按钮、图表、SVG、事件循环和 Qt Test 都来自 Qt。Qt 不是编译器，同一套 Qt 二进制文件还必须与编译器类型匹配，所以这里安装 `msvc2022_64`，不能换成 MinGW 套件。
- **CMake** 是构建配置工具。它读取 `CMakeLists.txt`，查找 Qt 和依赖，然后生成 Visual Studio 能执行的工程与编译规则。它不负责编辑代码，也不取代 MSVC。
- **Visual Studio 生成器/MSBuild** 是本次实际执行构建规则的后端。CMake 的 `-G 'Visual Studio 17 2022'` 选择它。Ninja 是另一种构建后端，本次没有使用它。
- **Git** 管理源码版本，也负责下载子模块。**PowerShell** 只是输入并组合这些命令的终端。

整个过程可以理解为：

```text
Git 准备完整源码
    ↓
CMake 读取 CMakeLists.txt，并找到 Qt
    ↓
Visual Studio/MSVC 编译、链接
    ↓
得到 Ripes.exe
    ↓
windeployqt 把运行所需的 Qt DLL 放到 exe 附近
```

“库”是别人已经写好的可复用代码；“SDK”是开发某个平台所需的一组头文件、库和工具；“DLL”是程序运行时动态加载的库文件。即使 `Ripes.exe` 已经编译成功，缺少所需 DLL 仍然无法在 Windows 上启动。

| 工具 | 本机版本或路径 | 用途 |
| --- | --- | --- |
| Windows 11 专业版 x64 | 26H2，内部版本 26300.10075 | 构建与运行环境 |
| PowerShell | 7.6.10 | 执行本文命令 |
| Git | 2.54.0.windows.1 | 获取仓库和子模块 |
| Visual Studio | Community 2022，17.10.35027.167 | 提供 MSVC 和 Windows SDK |
| MSVC | 19.40.33812，x64 | C++20 编译器 |
| Windows SDK | 10.0.22621.0 | Windows API 和链接库 |
| CMake | 3.28.3-msvc11 | Visual Studio 自带版本 |
| Qt | 6.9.3，MSVC 2022 64-bit | GUI、Charts、SVG 和 Qt Test |
| Python | 3.12.7 | libelfin 构建时生成 C++ 源文件，也可用于安装 Qt 的下载工具 |

Visual Studio 自带的 CMake 和 Ninja 未加入普通 PowerShell 的 `PATH`，但文件已经存在，无需重复安装：

```text
D:\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe
D:\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe
D:\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat
```

`PATH` 是 Windows 用来搜索命令的目录列表。一个程序“不在 PATH 中”只表示输入短名称（例如 `cmake`）时找不到它，并不表示没有安装；使用完整路径仍可运行。本文把完整路径保存到 PowerShell 变量中，既明确又不会永久修改系统配置。

## 3. 环境检查

在仓库根目录打开 PowerShell，先确认工具和子模块状态：

```powershell
$VSRoot = 'D:\Microsoft Visual Studio\2022\Community'
$CMake = "$VSRoot\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$CTest = "$VSRoot\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe"
$QtRoot = 'D:\Qt\6.9.3\msvc2022_64'

git --version
& $CMake --version
python --version
Test-Path "$VSRoot\VC\Auxiliary\Build\vcvars64.bat"
Test-Path "$QtRoot\lib\cmake\Qt6\Qt6Config.cmake"
Test-Path "$QtRoot\lib\cmake\Qt6Charts\Qt6ChartsConfig.cmake"
Test-Path "$QtRoot\lib\cmake\Qt6Svg\Qt6SvgConfig.cmake"
Test-Path "$QtRoot\lib\cmake\Qt6Test\Qt6TestConfig.cmake"
git submodule status
```

上面几种 PowerShell 写法需要先认识：

- `$VSRoot = '...'` 创建变量，后面可用 `$VSRoot` 代替长路径。这些变量只在当前 PowerShell 窗口中有效，关闭窗口后不会保留。
- 单引号字符串基本按原样使用；双引号字符串会展开其中的 `$变量`，所以 `$CMake` 能由 `$VSRoot` 拼出完整路径。
- `& $CMake --version` 中的 `&` 是“调用运算符”，表示运行变量中保存的程序路径。路径含空格时尤其需要这种写法。
- `Test-Path` 只检查文件或目录是否存在，不会修改任何内容。
- 命令中的 `#` 开头部分是注释，不会执行；文档中的提示符或输出内容也不要当作命令输入。
- `<目录>`、`<仓库地址>` 这类尖括号内容表示需要替换的占位符，不要连同尖括号原样输入；本文给出的 `D:\...` 实际路径则可以直接使用。

Qt 检查项应返回 `True`。如果 VSRTL 状态以 `-` 开头，按第 5 节初始化。如果普通终端找不到 `cmake`，可直接使用上面的绝对路径。Visual Studio 安装时需选中“使用 C++ 的桌面开发”，并安装 MSVC x64 工具、Windows SDK 和 CMake 工具。

## 4. 安装 Qt 6.9.3 到 D 盘

当前 `CMakeLists.txt` 使用：

```cmake
find_package(Qt6 6.8 COMPONENTS Core Widgets Svg Charts REQUIRED)
```

因此 Qt 5 或 Qt 6.5 均不满足当前源码要求。此次使用 `aqtinstall` 从 Qt 官方发布仓库安装 MSVC 2022 64 位套件和 `qtcharts`；`qtsvg` 会作为依赖自动安装。

这里的 `Core`、`Widgets`、`Svg`、`Charts` 是 Qt 的模块：基础能力通常在 Core，传统桌面界面在 Widgets，矢量图标在 Svg，性能曲线等图表在 Charts。CMake 会逐项检查这些模块，只缺一个也会在配置阶段停止。

Qt 可用下面的 Python 工具安装，也可在 Qt 官方安装器中选择相同的 MSVC x64 套件和模块。即使已经安装 Qt，构建时仍需准备 Python 3，供 libelfin 生成 C++ 源文件。本机使用 Python 3.12.7。

```powershell
python -m venv D:\Qt\aqt-venv
D:\Qt\aqt-venv\Scripts\python.exe -m pip install --upgrade pip aqtinstall

# 可选：查询仓库中实际存在的版本和模块
D:\Qt\aqt-venv\Scripts\python.exe -m aqt list-qt windows desktop --spec 6.9
D:\Qt\aqt-venv\Scripts\python.exe -m aqt list-qt windows desktop `
  --modules 6.9.3 win64_msvc2022_64

# 安装基础套件、Qt SVG 和 Qt Charts
D:\Qt\aqt-venv\Scripts\python.exe -m aqt install-qt `
  windows desktop 6.9.3 win64_msvc2022_64 `
  -m qtcharts -O D:\Qt
```

`python -m venv` 创建的是隔离的 Python 工具环境，只用于安装和运行 `aqtinstall`，它不是 Qt 本体。PowerShell 行末的反引号 `` ` `` 表示“下一行仍属于同一条命令”；反引号后不能再有空格。觉得多行命令难以输入时，可以把同一段合并成一行并删除反引号。`-O D:\Qt` 指定安装根目录，最终 Qt 位于其下的版本和工具链子目录。

验证安装：

```powershell
& D:\Qt\6.9.3\msvc2022_64\bin\qmake.exe -v
Test-Path D:\Qt\6.9.3\msvc2022_64\lib\cmake\Qt6\Qt6Config.cmake
Test-Path D:\Qt\6.9.3\msvc2022_64\lib\cmake\Qt6Charts\Qt6ChartsConfig.cmake
Test-Path D:\Qt\6.9.3\msvc2022_64\bin\windeployqt.exe
```

这里的 `qmake -v` 仅用于显示已安装的 Qt 版本。本工程采用 CMake，不使用 qmake 生成构建规则；后续仍应执行第 6 节的 CMake 命令。

已有此 Qt 版本时，检查路径和版本后可直接进入第 5 节。`D:\Qt\aqt-venv` 是下载工具的虚拟环境，Qt 本体位于独立的 `D:\Qt\6.9.3`，以后需要用 `aqtinstall` 时可以重新创建该虚拟环境。

## 5. 获取源码依赖

本次通过 GitHub HTTPS 成功下载 VSRTL 与 CMake 依赖。先按主仓库记录的提交检出 VSRTL：

```powershell
git submodule update --init --recursive
git submodule status --recursive
```

本次 VSRTL 检出的提交为：

```text
8497dd14fe80e57efcff4c424a9a3b6363d93eb7 external/VSRTL
```

子模块状态开头的空格表示已检出正确提交。`-` 表示尚未初始化，`+` 表示当前提交与主仓库记录不一致。首次 CMake 配置还会通过 FetchContent 下载固定版本的 cereal、Signals、magic_enum、libelfin 和 ELFIO。若下载失败，可先用 `git ls-remote https://github.com/mortbopet/VSRTL HEAD` 检查 HTTPS 连通性，再根据日志检查具体失败的仓库。

## 6. 配置 CMake

使用 Visual Studio 多配置生成器，以便同一个 `build-windows` 同时支持 Release 和 Debug。“生成器”决定 CMake 要生成哪种构建文件；“多配置”表示无需重新配置，就能从同一构建目录选择 Release 或 Debug：

```powershell
$VSRoot = 'D:\Microsoft Visual Studio\2022\Community'
$CMake = "$VSRoot\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$QtRoot = 'D:\Qt\6.9.3\msvc2022_64'

& $CMake -S . -B build-windows `
  -G 'Visual Studio 17 2022' `
  -A x64 `
  "-DCMAKE_PREFIX_PATH=$QtRoot" `
  -DRIPES_BUILD_TESTS=ON `
  -DRIPES_WITH_QPROCESS=ON `
  -DRIPES_BUILD_VERILATOR_PROCESSORS=OFF
```

各参数的含义如下：

- `-S .`：源码目录是当前目录；`.` 在 PowerShell 和多数命令行工具中表示“当前目录”。
- `-B build-windows`：把生成文件、中间文件和下载的依赖放在 `build-windows`，避免污染源码目录。这个目录不是最终安装目录，里面的文件由工具生成，不应手工修改。
- `-G 'Visual Studio 17 2022'`：选择 Visual Studio 2022 生成器。
- `-A x64`：生成 64 位程序，并与 `msvc2022_64` 版 Qt 保持一致。
- `-D名称=值` 设置 CMake 配置变量。`CMAKE_PREFIX_PATH` 指向 Qt 安装根目录。`RIPES_BUILD_TESTS=ON` 生成测试程序，`RIPES_WITH_QPROCESS=ON` 启用外部进程支持，`RIPES_BUILD_VERILATOR_PROCESSORS=OFF` 保持默认关闭。

这一步称为“配置”，不会得到最终的 `Ripes.exe`。成功标志是最后出现 `Configuring done`、`Generating done` 和 `Build files have been written to...`。如果失败，应从输出中向上寻找第一条包含 `Error` 或 `Could NOT find` 的关键错误；最后一行常常只是前面错误的结果。

本次从新目录完成配置约用 55 秒。最终识别结果如下。

```text
MSVC 19.40.33812.0
Windows SDK 10.0.22621.0
Qt 6.9.3
Configuring done
Generating done
Build files have been written to: .../build-windows
```

配置时出现的以下信息没有阻止构建：

- `Could NOT find WrapVulkanHeaders`：本工程的 Widgets/SVG/Charts 路径不需要 Vulkan。
- libelfin 的 `CMP0148`、`CMP0071`：第三方项目的 CMake 开发者警告。

不要为消除这两类提示额外安装 Vulkan SDK 或修改本机 Python。

## 7. 编译 Release

```powershell
& $CMake --build build-windows --config Release --parallel 4
```

`--build build-windows` 使用刚才生成的构建规则；`--config Release` 选择发布配置；`--parallel 4` 最多并行处理四项任务，以缩短编译时间。Release 会进行优化，适合日常运行和发布。Debug 包含更多调试信息、运行较慢，适合在调试器里定位源码问题。两者产物和 Qt DLL 不能混用。

构建成功后主要产物为：

```text
build-windows/Release/Ripes.exe
build-windows/test/Release/tst_assembler.exe
build-windows/test/Release/tst_cosimulate.exe
build-windows/test/Release/tst_expreval.exe
build-windows/test/Release/tst_reverse.exe
build-windows/test/Release/tst_riscv.exe
build-windows/test/Release/tst_stall.exe
```

本次首次 Release 编译和链接约用 5 分钟。日志中有 C4267、C4244、C4805 等警告，主要涉及整数转换以及处理器模板中的布尔与无符号值混用。

编译输出中的 `warning` 是潜在问题提示，本次不一定阻止生成程序；`error` 会导致当前目标失败。判断是否真正成功，应查看命令退出码并确认末尾出现 `Ripes.vcxproj -> ...\Ripes.exe`。在 PowerShell 中，外部程序运行后可输入 `$LASTEXITCODE`：通常 `0` 表示成功，非 `0` 表示失败。

## 8. 测试

### 8.1 CTest 当前不能直接发现测试

执行：

```powershell
& $CTest --test-dir build-windows -C Release --output-on-failure
```

当前会输出 `No tests were found!!!`。原因是 `test/CMakeLists.txt` 虽然调用了 `add_test`，顶层 CMake 当前没有调用 `enable_testing()` 或 `include(CTest)`，因此没有生成 `CTestTestfile.cmake`。状态码 0 只代表 CTest 自身正常结束，不能视为测试通过。

CTest 依赖 CMake 生成的注册文件来发现测试。现有 Qt Test 程序可以直接运行，见下节。

### 8.2 直接运行 Qt Test

从仓库根目录执行下面的命令。Qt DLL 由 `$QtRoot\bin` 提供，测试进程在 `build-windows/verification-logs` 内运行，日志和文件系统调用用例生成的临时文件都留在该目录。测试结束后恢复当前终端的环境变量。

```powershell
$logs = New-Item -ItemType Directory -Force .\build-windows\verification-logs
$tests = @(
  'tst_assembler',
  'tst_expreval',
  'tst_riscv',
  'tst_cosimulate',
  'tst_reverse',
  'tst_stall'
)

$oldPath = $env:Path
$oldPlatform = $env:QT_QPA_PLATFORM
try {
  $env:Path = "$QtRoot\bin;$env:Path"
  $env:QT_QPA_PLATFORM = 'offscreen'
  foreach ($test in $tests) {
    $report = Join-Path $logs.FullName "$test.txt"
    $testExe = (Resolve-Path ".\build-windows\test\Release\$test.exe").Path
    $proc = Start-Process -FilePath $testExe -WorkingDirectory $logs.FullName `
      -ArgumentList '-o', "`"$report,txt`"" -Wait -PassThru -WindowStyle Hidden
    Write-Host "$test exit code: $($proc.ExitCode)"
    Select-String -Path $report -Pattern '^FAIL!', '^Totals:' | ForEach-Object Line
  }
} finally {
  $env:Path = $oldPath
  $env:QT_QPA_PLATFORM = $oldPlatform
}
```

`QT_QPA_PLATFORM=offscreen` 让 Qt Test 在不显示窗口的模式下运行。`Start-Process -Wait -PassThru` 等待每个测试程序结束，再从 `ExitCode` 和 Qt Test 日志读取结果。

本机实测结果：

| 测试 | 结果 | Qt Test 汇总或失败点 |
| --- | --- | --- |
| `tst_assembler` | 通过 | 24 passed，0 failed |
| `tst_expreval` | 通过 | 3 passed，0 failed |
| `tst_riscv` | 通过 | 14 passed，0 failed |
| `tst_cosimulate` | 通过 | 7 passed，0 failed |
| `tst_reverse` | 通过 | 4 passed，0 failed |
| `tst_stall` | 通过 | 5 passed，0 failed |

反向测试在 offscreen 模式下有字体目录和图标资源警告，退出码仍为 0。

## 9. 部署 Qt 运行库

只编译出的 `Ripes.exe` 依赖 Qt DLL。先初始化 MSVC x64 环境，再调用 `windeployqt`：

```powershell
$VCVars = "$VSRoot\VC\Auxiliary\Build\vcvars64.bat"
$DeployQt = "$QtRoot\bin\windeployqt.exe"

& cmd.exe /d /c "call `"$VCVars`" && `"$DeployQt`" --release --compiler-runtime --no-translations `"build-windows\Release\Ripes.exe`""
if ($LASTEXITCODE -ne 0) { throw "windeployqt 失败，退出码 $LASTEXITCODE" }
Test-Path .\build-windows\Release\platforms\qwindows.dll
```

`windeployqt` 会分析 `Ripes.exe` 使用了哪些 Qt 模块，然后复制对应 DLL 和插件。这里借助 `cmd.exe` 调用 Visual Studio 的 `vcvars64.bat`，是因为批处理文件会设置 MSVC 运行库位置；这条命令的引号和转义较复杂，建议整行复制执行，不要拆开改写。部署是复制运行依赖，并不会重新编译程序。

部署目录包含 `Qt6Core.dll`、`Qt6Gui.dll`、`Qt6Widgets.dll`、`Qt6Svg.dll`、`Qt6Charts.dll`、`Qt6Network.dll`、`dxcompiler.dll`、`dxil.dll`、`vc_redist.x64.exe` 和 `platforms/qwindows.dll` 等插件。若目标机提示缺少 `VCRUNTIME140.dll` 或 `MSVCP140.dll`，可运行部署目录中的 `vc_redist.x64.exe`。本机的 CLI 和 GUI 验证在从当前进程的 `PATH` 移除 Qt SDK 和 Anaconda 路径后执行。

## 10. CLI 冒烟验证

用部署后的程序运行内置阶乘示例。该示例含 `mul`，此处选用支持 M 扩展的 `RV32_5S`。

CLI（命令行界面）适合自动测试和脚本调用；GUI（图形界面）适合交互使用。PowerShell 中以 `.\` 开头表示运行当前目录或其子目录里的文件。Windows 出于安全考虑通常不会自动在当前目录搜索程序，因此不要省略 `.\`。

```powershell
$exe = '.\build-windows\Release\Ripes.exe'
$logs = New-Item -ItemType Directory -Force .\build-windows\verification-logs
$args5s = '--mode cli --src examples\assembly\factorial.s -t asm --proc RV32_5S --isaexts M,C --timeout 20000 --cycles --iret --cpi --ipc --runinfo --json --output build-windows\cli-RV32_5S.json'
$p = Start-Process -FilePath $exe -ArgumentList $args5s -Wait -PassThru `
  -WindowStyle Hidden `
  -RedirectStandardOutput "$($logs.FullName)\cli-RV32_5S.stdout.log" `
  -RedirectStandardError "$($logs.FullName)\cli-RV32_5S.stderr.log"
Write-Host "Ripes exit code: $($p.ExitCode)"
(Get-Content "$($logs.FullName)\cli-RV32_5S.stdout.log" -Raw).Replace([string][char]0, '')
Get-Content .\build-windows\cli-RV32_5S.json
```

本机报告为：

```json
{
  "# instructions retired": 125,
  "CPI": 1.512,
  "IPC": 0.6613756613756614,
  "cycles": 189,
  "runinfo": {
    "ISA extensions": ["M", "C"],
    "processor": "RV32_5S",
    "source file": "examples\\assembly\\factorial.s"
  }
}
```

验证时同时检查 Ripes 进程退出码、示例输出 `Factorial value of 7 is 5040`、模拟程序输出 `Program exited with code: 0`，以及 JSON 中的处理器型号和统计数据。本次重定向的原始阶乘输出在数字前含有 NUL 字符，上面的读取命令去掉了这些字符。

当前提交新增的 `RV32_3S` 使用 RV32I。下面的程序检查一次存储后加载、紧邻加载的加法、条件分支和系统调用，预期打印 `43`。

```powershell
@'
.text
main:
    la t0, slot
    li t1, 42
    sw t1, 0(t0)
    lw t2, 0(t0)
    addi t3, t2, 1
    li t4, 43
    bne t3, t4, failed
    mv a0, t3
    li a7, 1
    ecall
    li a7, 10
    ecall
failed:
    li a0, 1
    li a7, 93
    ecall

.data
slot: .word 0
'@ | Set-Content -Encoding ascii .\build-windows\rv32-3s-smoke.s

$args3s = '--mode cli --src build-windows\rv32-3s-smoke.s -t asm --proc RV32_3S --timeout 20000 --cycles --iret --cpi --ipc --runinfo --json --output build-windows\cli-RV32_3S.json'
$p = Start-Process -FilePath $exe -ArgumentList $args3s -Wait -PassThru `
  -WindowStyle Hidden `
  -RedirectStandardOutput "$($logs.FullName)\cli-RV32_3S.stdout.log" `
  -RedirectStandardError "$($logs.FullName)\cli-RV32_3S.stderr.log"
Write-Host "Ripes exit code: $($p.ExitCode)"
Get-Content "$($logs.FullName)\cli-RV32_3S.stdout.log"
Get-Content .\build-windows\cli-RV32_3S.json
```

实测输出为 `43` 和 `Program exited with code: 0`，Ripes 进程返回 0。JSON 报告显示 `RV32_3S` 在 18 个周期内完成了 13 条指令。

## 11. GUI 冒烟验证

正常人工启动：

```powershell
& .\build-windows\Release\Ripes.exe
```

下面的脚本等待 5 秒，检查主窗口句柄，再结束本次启动的进程。

```powershell
$proc = Start-Process `
  -FilePath '.\build-windows\Release\Ripes.exe' `
  -WorkingDirectory '.\build-windows\Release' `
  -PassThru -WindowStyle Hidden

try {
  Start-Sleep -Seconds 5
  $proc.Refresh()
  if ($proc.HasExited) {
    throw "Ripes GUI 启动失败，退出码 $($proc.ExitCode)"
  }
  if ($proc.MainWindowHandle -eq [IntPtr]::Zero) {
    throw 'Ripes GUI 未创建主窗口'
  }
  Write-Host "主窗口标题 $($proc.MainWindowTitle)"
} finally {
  if (-not $proc.HasExited) { $proc.Kill() }
}
```

实测主窗口标题为 `Ripes`。自动发送关闭请求后，进程在 10 秒内未退出，由脚本结束。窗口交互和正常关闭尚未验证。

## 12. 后续增量构建

依赖已经下载、CMake 已配置后，日常只需：

```powershell
$CMake = 'D:\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $CMake --build build-windows --config Release --parallel 4
```

修改 CMake 文件或切换 Qt 路径时重新运行“配置 CMake”命令。需要调试时执行：

```powershell
& $CMake --build build-windows --config Debug --parallel 4
```

多配置生成器的 Debug 程序位于 `build-windows/Debug`，运行前应使用 `windeployqt --debug`，不能混用 Release DLL。

修改普通 `.cpp`/`.h` 文件后通常只需再次执行构建命令，MSVC 会只重新编译受影响的文件，这叫“增量构建”。新增文件、修改 `CMakeLists.txt` 或更换 Qt 后应重新执行配置命令。CMake 会把上次选择的路径和选项保存在构建目录的 `CMakeCache.txt` 中，这就是“CMake 缓存”。若旧缓存造成异常，可以新建另一个构建目录（例如 `build-windows-clean`）重新配置；不要为了清理构建缓存而删除 `src`、`external` 或整个仓库。

新手日常开发可以遵循这个循环：修改 `src` 中的源码，执行 Release 或 Debug 增量构建，运行相关测试，再启动 Ripes 检查功能。`git status --short` 用于查看哪些源码或文档被修改，`git diff` 用于查看具体差异；两条命令都只读取状态，不会修改文件。

常见中断可以先按下表检查：

| 现象 | 最先检查 |
| --- | --- |
| 提示找不到 `cmake` | 使用 `$CMake` 保存的完整路径，并运行 `Test-Path $CMake` |
| CMake 提示找不到 Qt6、Charts、Svg 或 Test | 检查 `$QtRoot`，确认第 3 节中的 Qt CMake 路径均返回 `True` |
| libelfin 配置提示找不到 PythonInterp | 安装 Python 3 并确保 PowerShell 能执行 `python --version`，再运行第 6 节 |
| CMake 提示 VSRTL 文件不存在 | 运行 `git submodule status`；开头为 `-` 时重新初始化子模块 |
| PowerShell 把下一行当成新命令 | 检查上一行末尾反引号后是否存在空格，或把多行命令合并成一行 |
| 启动时提示缺少 Qt6 DLL 或平台插件 | 重新执行第 9 节的 `windeployqt`，确认 `platforms/qwindows.dll` 存在 |
| 编译突然失败，但之前能成功 | 从输出中找第一条 `error`；若刚改过 CMake/Qt 路径，用新构建目录重新配置 |

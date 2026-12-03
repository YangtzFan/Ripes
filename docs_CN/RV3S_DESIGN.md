# RV3S 三级流水线模拟器开发项目

本文介绍当前仓库中 RV3S 模型的代码组织与实现原理，以实际源码为准。模型采用 **取指（F）→执行（E）→写回（W）** 的三级顺序流水线，借鉴 riscv-mini 的微架构组织方式。

## 第一章 整体代码结构

### 1.1 新增模型环境适配

在 Ripes 中新增处理器模型，首先需要让构建系统编译它、让模型注册表能够创建它，并为界面提供对应的布局资源，环境需要新增或修改的代码如下：

- **新增模型源码目录 `src/processors/RISC-V/rv3s/`**：在 `rv3s.h` 中定义处理器类，继承 `RipesVSRTLProcessor`，建立数据通路，并实现各流水级状态、寄存器与内存访问、时钟推进等接口；流水寄存器、冒险控制及专用组件分别放在其他头文件中。这里实现的是处理器本身，而不是重新编写汇编器或用户界面。
- **修改 `src/processors/CMakeLists.txt`**：加入 `create_vsrtl_processor(RISC-V rv3s)`，将模型目录纳入构建，配置其 VSRTL 和公共 RISC-V 组件依赖。仅创建源码目录，并不会自动生成模型的构建目标。
- **修改 `src/processorregistry.h`**：在 `ProcessorID` 枚举中增加 `RV32_3S`，为新模型提供唯一标识，供处理器选择及测试代码使用。
- **修改 `src/processorregistry.cpp`**：包含模型头文件，通过 `ProcInfo<vsrtl::core::RV3S<uint32_t>>` 和 `addProcessor()` 注册模型，配置显示名称、模型说明、布局资源、流水级显示位置及默认寄存器初值。注册后，框架才能根据模型标识创建对应处理器。
- **新增 `src/processors/RISC-V/rv3s/rv3s_layout.json`**：为可视化数据通路定义组件位置和显示属性。布局中的组件名需要与 C++ 模型中的实例名对应；布局文件本身不建立硬件连线。
- **修改 `src/processors/layouts.qrc`**：加入 `RISC-V/rv3s/rv3s_layout.json`，把布局打包为 Qt 资源，使注册信息中的 `:/layouts/RISC-V/rv3s/rv3s_layout.json` 路径能够被加载。
- **接入 `test/` 下的测试代码**：为新模型增加指令测试、模型差分比较及必要的专属检查。当前 RV3S 使用独立的 `test/tst_rv3s.cpp`，并在 `test/CMakeLists.txt` 中通过 `create_qtest(tst_rv3s)` 注册；后续若复用 `tst_riscv.cpp` 等已有入口则在对应测试类中增加模型测试函数。

### 1.2 模型源代码分工

模型主体位于 `src/processors/RISC-V/rv3s/`：

- **`rv3s.h`：顶层处理器与数据通路连接。** 定义 `RV3S` 处理器类，实例化取指、译码、运算、访存和写回所需的组件，并连接各级数据与控制信号；同时实现 Ripes 所需的流水级状态、寄存器与内存访问、退休计数、复位及反向执行等接口。
- **`rv3s_regs.h`：流水寄存器定义。** 定义保存指令和有效位的 `RV3S_FE`、保存指令 PC 的 `RV3S_FE_PC`，以及保存执行结果和写回控制信息的 `RV3S_EW`。前两个组件并列构成 F/E 边界，后者构成 E/W 边界，负责让数据及其控制信息同步进入下一级。
- **`rv3s_hazard.h`：冒险与流水线推进控制。** 定义 `RV3SHazardUnit`，根据 load、分支跳转和 ECALL 等情况，产生 PC 来源选择、F/E 使能与清零、E/W 清零及 ECALL 暂停信号，协调保持、插入气泡和冲刷操作。
- **`rv3s_units.h`：模型专用辅助组件。** 定义 PC 来源枚举 `RV3SPcSrc`、W 级 ALU 结果到 E 级的旁路组件 `RV3SBypass`，以及只允许精确 ECALL 编码进入宿主系统调用路径的 `RV3SSysFilter`。
- **`rv3s_layout.json`：数据通路可视化布局。** 配置组件在界面中的位置、方向及显示属性，按组件名与顶层模型对应。

## 第五章 系统组件

### 5.1 系统调用指令

Ripes 中的 RV3S、单周期、五级流水线等模型使用共享的 `EcallChecker` 类，定义在 `src/processors/RISC-V/rv_ecallchecker.h`；RVISS 软件解释器则直接调用 `trapHandler`，不使用该组件。

Ripes 中的共享译码器 `Decode` 类将 SYSTEM 类指令（ECALL、EBREAK、MRET、CSR 读写等）统一映射为 `RVInstr::ECALL`，其代码定义在 `src/processors/RISC-V/rv_decode.h`。

Ripes 约定执行 ECALL 时将向模拟器请求服务，`a7` 指定服务编号，参数放在 `a0` 等寄存器中。RV3S 继续遵循这一约定执行。

需要注意的是，在 riscv-mini 中，ECALL 指令无需停顿流水线，但是出于这里的定义，必须要等待上一条指令写回。因为假定前一条指令操作了 `a0` 或 `a7` 寄存器，这条指令可能还没有写回，导致 ECALL 读取到错误的数据。

`EcallChecker` 模块端口

- **`opcode`（输入，`RVInstr` 枚举变量）**：接收执行级的译码结果，用于识别 ECALL。
- **`stallEcallHandling`（输入，1 位）**：由冒险单元控制；为 1 时暂缓系统调用，为 0 时允许处理，确保前序寄存器写回已经完成。
- **`dummy`（输出，1 位）**：供仿真框架求值时触发系统调用检查，输出恒为 0，不表示服务返回值。
- **`syscallExit`（输出，1 位）**：表示系统调用要求退出程序，用于清空流水线前端。

模块在确认当前为 ECALL、无需暂停且未处于回调处理过程中后，通过 `trapHandler` 将控制权交给 Ripes 环境。随后调用 `ProcessorHandler::syscallTrap()` 根据当前 ISA（即 RISC-V）读取服务编号寄存器（`a7`）选择服务，然后借助参数寄存器（`a0` 和 `a1`）完成相应服务。

当前 Ripes 的 RISC-V 系统调用管理器注册了以下 19 种服务。

| 类别 | 服务编号（`a7`） | 服务 | 功能 |
| --- | --- | --- | --- |
| 输出 | 1 | PrintInt | 打印有符号整数。 |
| 输出 | 2 | PrintFloat | 打印浮点数。 |
| 输出 | 4 | PrintStr | 打印字符串。 |
| 输出 | 11 | PrintChar | 打印字符。 |
| 输出 | 34 | PrintIntHex | 以十六进制打印整数。 |
| 输出 | 35 | PrintIntBinary | 以二进制打印整数。 |
| 输出 | 36 | PrintIntUnsigned | 打印无符号整数。 |
| 程序控制 | 10 | Exit | 以退出码 0 结束程序。 |
| 程序控制 | 93 | Exit2 | 以指定退出码结束程序。 |
| 内存管理 | 214 | brk | 调整堆边界并写入 `a0`。 |
| 文件与目录 | 17 | GetCWD | 获取当前工作目录并写入 `a0`。 |
| 文件与目录 | 57 | Close | 关闭文件。 |
| 文件与目录 | 62 | LSeek | 调整文件读写位置。 |
| 文件与目录 | 63 | Read | 从文件描述符读取数据并写入 `a0`。 |
| 文件与目录 | 64 | Write | 向文件描述符写入数据。 |
| 文件与目录 | 80 | FStat | 获取文件状态并写入 `a0`。 |
| 文件与目录 | 1024 | Open | 打开文件并将文件描述符写入 `a0`。 |
| 时间与计数 | 30 | TimeMs | 获取毫秒时间写入 `a0` 和 `a1`。 |
| 时间与计数 | 31 | Cycles | 获取模拟器周期计数写入 `a0` 和 `a1`。 |

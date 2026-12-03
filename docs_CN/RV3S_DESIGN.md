# RV3S 三级流水线模拟器开发项目

本文介绍当前仓库中 RV3S 模型的代码组织与实现原理，以实际源码为准。模型采用 **取指（F）→执行（E）→写回（W）** 的三级顺序流水线，借鉴 riscv-mini 的部分微架构组织方式，但不是其 Chisel 源码的逐行移植。

## 第一章 整体代码结构

### 1.1 新增模型环境适配

在 Ripes 中新增处理器模型，首先需要让构建系统编译它、让模型注册表能够创建它，并为界面提供对应的布局资源，环境需要新增或修改的代码如下：

- **新增模型源码目录 `src/processors/RISC-V/rv3s/`**：在 `rv3s.h` 中定义处理器类，继承 `RipesVSRTLProcessor`，建立数据通路，并实现各流水级状态、寄存器与内存访问、时钟推进等接口；流水寄存器、冒险控制及专用组件分别放在其他头文件中。这里实现的是处理器本身，而不是重新编写汇编器或用户界面。
- **修改 `src/processors/CMakeLists.txt`**：加入 `create_vsrtl_processor(RISC-V rv3s)`，将模型目录纳入构建，配置其 VSRTL 和公共 RISC-V 组件依赖。仅创建源码目录，并不会自动生成模型的构建目标。
- **修改 `src/processorregistry.h`**：在 `ProcessorID` 枚举中增加 `RV32_3S`，为新模型提供唯一标识，供处理器选择及测试代码使用。
- **修改 `src/processorregistry.cpp`**：包含模型头文件，通过 `ProcInfo<vsrtl::core::RV3S<uint32_t>>` 和 `addProcessor()` 注册模型，配置显示名称、模型说明、布局资源、流水级显示位置及默认寄存器初值。注册后，框架才能根据模型标识创建对应处理器。
- **新增 `src/processors/RISC-V/rv3s/rv3s_layout.json`**：为可视化数据通路定义组件位置和显示属性。布局中的组件名需要与 C++ 模型中的实例名对应；布局文件本身不建立硬件连线。
- **修改 `src/processors/layouts.qrc`**：加入 `RISC-V/rv3s/rv3s_layout.json`，把布局打包为 Qt 资源，使注册信息中的 `:/layouts/RISC-V/rv3s/rv3s_layout.json` 路径能够被加载。
- **接入 `test/` 下的测试代码**：为新模型增加指令测试、模型差分比较及必要的专属检查。当前 RV3S 使用独立的 `test/tst_rv3s.cpp`，并在 `test/CMakeLists.txt` 中通过 `create_qtest(tst_rv3s)` 注册；后续若复用 `tst_riscv.cpp` 等已有入口，则应在对应测试类中增加模型测试函数。

### 1.2 模型源代码分工

模型主体位于 `src/processors/RISC-V/rv3s/`：

- **`rv3s.h`：顶层处理器与数据通路连接。** 定义 `RV3S` 处理器类，实例化取指、译码、运算、访存和写回所需的组件，并连接各级数据与控制信号；同时实现 Ripes 所需的流水级状态、寄存器与内存访问、退休计数、复位及反向执行等接口。
- **`rv3s_regs.h`：流水寄存器定义。** 定义保存指令和有效位的 `RV3S_FE`、保存指令 PC 的 `RV3S_FE_PC`，以及保存执行结果和写回控制信息的 `RV3S_EW`。前两个组件并列构成 F/E 边界，后者构成 E/W 边界，负责让数据及其控制信息同步进入下一级。
- **`rv3s_hazard.h`：冒险与流水线推进控制。** 定义 `RV3SHazardUnit`，根据 load、分支跳转和 ECALL 等情况，产生 PC 来源选择、F/E 使能与清零、E/W 清零及 ECALL 暂停信号，协调保持、插入气泡和冲刷操作。
- **`rv3s_units.h`：模型专用辅助组件。** 定义 PC 来源枚举 `RV3SPcSrc`、W 级 ALU 结果到 E 级的旁路组件 `RV3SBypass`，以及只允许精确 ECALL 编码进入宿主系统调用路径的 `RV3SSysFilter`。
- **`rv3s_layout.json`：数据通路可视化布局。** 配置组件在界面中的位置、方向及显示属性，按组件名与顶层模型对应。

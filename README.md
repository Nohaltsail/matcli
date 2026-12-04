# matcli

> **平台:仅限 Windows x64。** matcli.exe 是 Windows PE 可执行文件,依赖
> MATLAB 的 Windows `libeng.dll`/`libmx.dll`,不能在其他平台运行
> (macOS/Linux 请用 MATLAB 自带的 `matlab -batch`)。

MATLAB Engine API 的 CLI 封装 —— 把 MATLAB/Simulink 变成可脚本化的命令行工具。
风格对齐 [guicli](../Guicli):一次性命令 + 交互模式(stdin 管道喂脚本的用法必须可用)。

```
matcli eval "disp(sqrt(4))"
printf 'put a 1,2,3\neval disp(sum(a))\nexit\n' | matcli -i
```

## 帮助体系

```
matcli --help          # 总览:有哪些命令、每个命令做什么
matcli eval --help     # 单命令:参数、选项、详细解释、示例
matcli help eval       # 同上(-h 亦可,交互模式内同样可用)
```

## 命令一览(23 个;引擎层覆盖 Engine C API 全部 9 个官方函数)

引擎层(1:1 官方 API):

| 命令 | Engine API | 说明 |
|---|---|---|
| `status` | (LoadLibrary/COM 探测) | 检查运行时、automation server、会话状态(started/attached),不启动 MATLAB |
| `open [--single-use\|--attach] [cmd]` | engOpen / engOpenSingleUse | 显式启动或附着会话 |
| `attach` | COM + engOpen | 附着到已运行的 MATLAB(需目标侧 enableservice('AutomationServer',true)) |
| `close` | engClose(仅自建会话) | 关闭会话;附着会话只断开,MATLAB 保持运行 |
| `eval <statement...>` | engOutputBuffer + engEvalString | 执行语句,打印捕获的回显 |
| `get <varname>` | engGetVariable + mx* | 读变量:标量 `3.14`,矩阵 `[1 2; 3 4]`,字符串原文 |
| `put <varname> <value...>` | mx* + engPutVariable | 写变量:数字列表→矩阵(分号分行),其余→字符串 |
| `visible [on\|off]` | engGetVisible / engSetVisible | 查询/设置引擎窗口可见性 |

便利命令(官方 `engEvalString` 通道的包装,`feval` 参数自动推断类型):

| 命令 | 等价 MATLAB | 说明 |
|---|---|---|
| `feval <fn> [args...]` | `feval('fn', args...)` | 调函数并显示返回值;数字/`'字符串'`/标识符(变量名)自动区分 |
| `who` / `whos` | `who` / `whos` | 列工作区变量(紧凑/详细) |
| `clear [varname...]` | `clearvars [a b]` | 清空全部或指定变量 |
| `save <file.mat> [vars...]` | `save('f','a')` | 保存变量到 MAT 文件 |
| `load <file.mat> [vars...]` | `load('f','a')` | 从 MAT 文件载入变量 |
| `cd [dir]` / `pwd` / `dir [pat]` | `cd` / `pwd` / `dir` | MATLAB 侧目录查看/切换/列目录 |
| `which <name>` | `which('name')` | 定位函数/文件路径 |
| `type <name>` | `type('name')` | 打印 m 文件内容 |
| `ver` | `version, matlabroot` | MATLAB 版本与安装根目录 |
| `run <file.m>` | 脚本内容整体 eval | 把 .m 文件当脚本执行 |
| `version` / `help [cmd]` / `exit` | — | matcli 版本 / 帮助 / 退出交互模式 |

一次性命令(eval 系全部)在无会话时自动 `open`,无需手动 open。

**能力边界**:官方 C Engine API 只有上表 9 个函数(这是完整清单,`engine.h`
就这么多);Python/C++ 的 `connect_matlab` 连共享会话在 C API 中无对应物,
matcli 不提供——需要共享会话时用 MATLAB 侧 `matlab.engine.shareEngine` +
Python API。

## 架构决策(实现要点)

### 1. 用 C 版 Engine API,不用 C++ 版

| | C 版(`engine.h`) | C++ 版(`MatlabEngine.hpp`) |
|---|---|---|
| ABI | C,编译器无关 | MSVC C++ ABI |
| MinGW 能否调用 | ✅ | ❌(与本项目 MinGW 工具链 ABI 不兼容) |

封装了 `engine.h` 的全部 9 个 C API(见上表);mx 侧
`mxCreateDoubleMatrix` `mxCreateString` `mxDestroyArray` `mxGetPr`
`mxIsChar` `mxIsDouble` `mxGetM` `mxGetN` `mxGetString` `mxGetClassName`
在 get/put 内部使用。

### 2. 运行时动态加载 DLL —— 构建机不需要 MATLAB

`LoadLibrary("libeng.dll")` + `GetProcAddress` 全部函数指针:
- 构建零依赖(本机未装 MATLAB 也能编译/分发)
- 运行时找不到 DLL → 输出可操作的错误(装 MATLAB / 设 `MATCLI_MATLAB_ROOT` / 加 PATH)
- DLL 搜索顺序:`MATCLI_MATLAB_ROOT\bin\win64` → PATH → `C:\Program Files\MATLAB\*\bin\win64`(glob,取最新)
- `engOpenSingleUse` / `mxIsDouble` / `mxGetClassName` 按可选符号解析(老版本缺失不影响其他功能)

### 3. 会话模型(R2025b 实测,已推翻早期假设)

- **engOpen 在 Windows 上会复用已运行的 MATLAB automation server**:
  - 有 server(如之前的 matcli 会话,或用户 GUI 开了 `enableservice('AutomationServer',true)`)
    → 附着,工作区跨进程共享,单次调用 ~0.8s
  - 无 server → 冷启动隐藏 MATLAB(10-60s,仅首次)
- **附着判定**:打开前用 COM `GetActiveObject("matlab.application")` 探测;
  本来就有 server → attached 模式
- **安全 close**:attached 会话 `close` 只断开、**绝不 engClose**——不会误杀
  用户开着的 MATLAB;自建会话才走 engClose
- **普通 GUI MATLAB 默认不可附着**(`enableservice('AutomationServer')` 默认 0):
  需在目标 MATLAB 里执行 `enableservice('AutomationServer', true)`
  (可写入 startup.m),然后 `matcli attach`
- **多实例限制**:COM ROT 只能拿到第一个 automation server,暂不支持按 PID 选择
- 交互模式 / stdin 管道:会话常驻复用同一引擎;长流程仍推荐管道
- 自建会话 close 后同进程不能再 open(engine 库限制,见 4b);一次性进程不受影响

### 4. 编码与输出捕获(R2025b 真机实测结论)

- 语句输入:R2020a(9.8)起 MATLAB 源码编码为 **UTF-8**,之前为系统 ACP(GBK)。
  matcli 在 `open` 后用 `version` 自动探测,按版本选择发送编码
- mx* 通道(`mxCreateString`/`mxGetString`)始终使用**系统 ACP**:put/get
  在 UTF-8 与 ACP 间转换
- 输出捕获:**R2025b 的 `engOutputBuffer` 注册后永不填充**(diary 也失效),
  改走 `matcliOut = evalc(...)` 变量通道 —— `engGetVariable` + `mxGetString`
  取回,A→UTF-8 转换后打印。错误经 `try/catch/getReport` 变为文本并返回失败
- 控制台统一 UTF-8(`SetConsoleOutputCP(CP_UTF8)`)

### 4b. R2025b 真机实测的限制(已在命令内给出明确报错/文档)

| 现象 | 处理 |
|---|---|
| **自建**会话 `close` 后同进程再 `open` 永久失败(engine 库限制,等 40s 重试无效) | open 返回明确错误"重启 matcli";一次性命令每条独立进程,不受影响;**附着**会话 close 仅断开,可再次 attach |
| 附着会话误杀用户 MATLAB 的风险 | 打开前 COM 探测既有 automation server;attached 会话 close 只断开,绝不 engClose(实测已保护) |
| 语句/脚本含 `print`/`exportgraphics` 时,**该次调用的文本回显可能丢失**(文件/PNG/slx 照常生成) | 结果存变量后用 `get` 读取;文本输出放独立命令 |
| `mxIsChar`/`mxIsDouble` 返回 `bool`(1 字节),按 `int` 取会读到垃圾高位 | typedef 已按 bool 声明 |
| MATLAB DLL 的嵌套依赖不随 `LOAD_WITH_ALTERED_SEARCH_PATH` 解析 | 加载前把 `bin\win64` 前插到本进程 PATH(实测有效) |
| 静态析构阶段调 `engClose` 段错误 | 在 main/交互模式退出前显式 close |

MATLAB 搜索顺序(`status` 可验证):`MATCLI_MATLAB_ROOT\bin\win64` → PATH →
`C:\Program Files\MATLAB\*` / `C:\MATLAB\*` / `D:\MATLAB\*` / `D:\Matlab*`(取最新)。

### 5. 交互模式细节(guicli 实战经验)

- 逐行读 stdin,`exit`/`quit` 或 EOF 退出 —— **管道喂脚本必须能用**
- 命令解析沿用 guicli 规则:空白分词 / 双引号成组 / `\` 转义下一字符
- **bash 侧的坑**(guicli 实测):命令文本里的 `\\` 会被 Bash 工具层折叠成 `\`;
  含反斜杠的语句要写四个,或走 stdin 管道传原始字节

## Simulink 操作(完全支持,无需专用命令)

Simulink/Stateflow 的"UI 操作"全部是 MATLAB 命令,`eval`/`feval`/`run` 直接覆盖:

| 你想做的事 | matcli 写法 |
|---|---|
| 建模 | `matcli eval "new_system('m'); add_block('simulink/Sources/Sine Wave','m/src')"` |
| 连线 | `matcli eval "add_line('m','src/1','gain/1','autorouting','on')"` |
| 设参 | `matcli eval "set_param('m/src','Amplitude','2')"`(参数值是字符串) |
| 看画布 | `matcli visible on` + `eval "open_system('m')"`(不设则纯后台,仿真无需窗口) |
| 仿真 | `matcli eval "r=sim('m')"` 或 `matcli feval sim "'m'"` |
| 读结果 | 先 `eval "y=r.y.Data"`(SimulationOutput 对象需转数值),再 `matcli get y` |
| 无头出图 | `eval "figure('Visible','off'); plot(t,y); print(gcf,'-dpng','out.png')"` |
| 保存模型 | `matcli eval "save_system('m')"` → `m.slx` |
| 整套流程 | `matcli run examples/simulink_demo.m`(建模→连线→仿真→导出 PNG→存 .slx) |

完整可跑示例见 `examples/simulink_demo.m`。长流程建议走管道会话
(`printf 'run ... \nexit\n' | matcli -i`)避免每条命令冷启动 MATLAB。

注意:
- 需要 MATLAB 装了 Simulink(`matcli ver` 回显里确认)
- `set_param` 的参数值一律是字符串(`'2'` 不是 `2`)
- `feval` 传模型名要用单引号包成字符串:`matcli feval sim "'m'"`
- **GUI 点 Run vs headless `sim()` 结果变量不同**:R2025b 默认
  "Single simulation output",GUI Run 后结果在 `out`(`out.y.Data`);
  headless `r=sim('m')` 用 `r.y.Data`
- **DLP 环境**:MATLAB 写的文本文件用 shell(`cat`/PowerShell)读到可能是密文,
  用 `matcli cat <file>` / `matcli type <file>`(走 MATLAB 读取)拿明文

## 配套 Claude Code 技能(开箱即用)

`dist/matcli.skill` —— 内含静态二进制(`bin/matcli.exe`,无需安装、无需 PATH)、
Simulink 完整示例(`scripts/simulink_demo.m`)与使用要点(会话经济性/引号与
反斜杠坑/Simulink 流程)。安装方式:解压到 `~/.claude/skills/` 或在
Claude Code 中导入;源码就位 `C:\Users\9007940\.claude\skills\matcli\`。

技能自述:`matcli --help` / `matcli <cmd> --help` 即全部文档,无需记忆命令表。

## 构建与测试

纯静态编译(MinGW `-static`):产物是单文件 `matcli.exe`(约 3.2MB),
只依赖 Windows 系统 DLL(KERNEL32 / msvcrt),无需随附任何 MinGW 运行时,可直接分发。

```bash
cd D:/WKSP/1my/matcli
cmake -B build -G Ninja
cmake --build build
bash tests/smoke.sh        # 全量冒烟测试(无需安装 MATLAB)
./build/bin/matcli --help
./build/bin/matcli status  # 未装 MATLAB 时应给出可操作的错误
./build/bin/matcli eval "disp(1)"
```

`tests/smoke.sh` 用桩 DLL(`tests/stub_engine.c`,导出全部 Engine API 符号)验证:
动态加载与函数解析、eval/get/put/feval/save/load/cd 等全部命令链路、管道会话、
帮助体系、无 MATLAB 时的可操作错误。装了 MATLAB 后再跑
`eval`/`whos`/Simulink 冒烟用例做真机验证。

## 实现清单(全部完成,含 R2025b 真机验证)

- [x] `src/matlab_engine.cpp` — 动态加载 + 会话 + eval/get/put/visible(全 9 个 Engine API)
- [x] `src/cli_interface.cpp` — 命令解析 + 分发 + 25 个命令 + 交互模式 + `--help` 帮助体系
- [x] **attach 会话共享**(v1.3.0):COM 探测 automation server → 附着复用工作区;
  附着会话 close 只断开不误杀;`status` 报告 started/attached;`cat` 别名(DLP 读明文)
- [x] `tests/` — 桩引擎 + 冒烟测试(28 项断言,ALL PASS,无需 MATLAB)
- [x] **R2025b 真机全量验证**(2026-12-03,D:\Matlab-R2025b):
  eval/get/put/feval/who/whos/clear/save/load/cd/pwd/dir/which/type/ver/
  visible/open/close/run 全部通过;中文读写与错误报告正常;
  发现并修复 4 个兼容性 bug(见 4b 节)
- [x] **Simulink 真机验证**:建模(sine→gain→To Workspace)→ 设参 → 连线 →
  `sim` 仿真 → 数据导出(get y: 51 采样正弦)→ 无头 PNG 导出 → `.slx` 保存,
  `examples/simulink_demo.m` 一条命令全流程通过
- [ ] 真机验证(装了 MATLAB 之后):`whos` 中文回显、Simulink 冒烟用例

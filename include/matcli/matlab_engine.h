#pragma once

#include <string>

namespace matcli {

/**
 * MATLAB Engine 会话(C 版 Engine API,运行时动态加载 libeng.dll/libmx.dll)
 *
 * 覆盖 engine.h 的全部 9 个 C API:
 *   engOpen / engOpenSingleUse / engClose / engEvalString / engOutputBuffer /
 *   engGetVariable / engPutVariable / engSetVisible / engGetVisible
 * (mx* 系列由 get/put 内部使用)
 *
 * 设计要点:
 * - C ABI 与编译器无关,MinGW 可直接调用(C++ 版 MatlabEngine 绑定 MSVC ABI)
 * - LoadLibrary 动态加载,构建机无需安装 MATLAB
 * - 进程退出即会话结束:一次性命令每次 engOpen(慢);
 *   交互模式(stdin 管道)内会话常驻 —— 长会话的正确用法
 * - 编码约定:本进程内部与控制台一律 UTF-8;与 MATLAB 交互时在
 *   引擎边界做 UTF-8 ↔ 系统 ACP(中文 Windows 为 GBK)转换
 */
class MatlabEngine {
public:
    struct Status {
        bool ok = false;
        std::string msg;
    };

    static MatlabEngine& instance();

    // 探测已运行的 MATLAB automation server(COM,不启动 MATLAB)。
    // 多实例时只能看到第一个(COM ROT 限制)。
    static bool automation_server_present();

    // ---- 动态库加载(幂等) ----
    // 搜索顺序:MATCLI_MATLAB_ROOT\bin\win64 → PATH →
    // C:\Program Files\MATLAB\*\bin\win64(glob,取最新版本)
    // 失败信息可操作:告知装 MATLAB / 设环境变量 / 加 PATH
    Status load_runtime();

    // ---- 会话管理 ----
    // start_cmd 为空 = 启动默认隐藏 MATLAB(首次 10-60 秒);
    // 传入 "matlab -nosplash ..." 可定制(Windows 上 engOpen 通常忽略)
    // 若打开前已存在 MATLAB automation server(COM 可发现),则为附着模式:
    // 共享其工作区,close 时只断开不关闭 MATLAB(R2025b 实测 engOpen 会复用)
    Status open(const std::string& start_cmd = "");

    // 显式附着到已运行的 MATLAB automation server。
    // 目标 MATLAB 需先执行 enableservice('AutomationServer', true);
    // 找不到 server 时返回可操作提示。附着会话 close = 仅断开。
    Status attach();

    // engOpenSingleUse:独占 MATLAB 进程,close 后立即退出(适合隔离任务)
    Status open_single_use(const std::string& start_cmd = "");

    Status close();
    bool is_open() const;
    // true = 附着到已有 MATLAB(close 仅断开);false = 本进程启动的会话
    bool is_attached() const;

    // 运行时定位到的 MATLAB 根目录(load_runtime 之后有效)
    const std::string& matlab_root() const;

    // ---- 核心执行(engEvalString,输出经 evalc 通道捕获) ----
    // R2025b 实测:engOutputBuffer 注册后永不填充,故输出捕获改走
    //   matcliOut = evalc(用户语句) → engGetVariable + mxGetString
    // 错误经 try/catch + getReport 转成文本并以 !ok 返回。
    // 已知限制:语句中含 print/exportgraphics 时,该次调用的文本回显
    // 可能丢失(文件/数据不受影响,R2025b evalc 与图形导出的交互问题)。
    Status eval(const std::string& statement, std::string* output = nullptr);

    // ---- 变量读写(engGetVariable / engPutVariable + mx*) ----
    // get:char → 原文;double 标量 → "3.14";double 矩阵 → "[1 2; 3 4]";
    //      其他类型(logical/cell/struct...)报错
    Status get_var(const std::string& name, std::string* value);

    // put:value 全为数字/逗号/空格/分号 → double 矩阵(分号分行);
    //      否则按字符串存入
    Status put_var(const std::string& name, const std::string& value);

    // ---- 引擎窗口可见性(engSetVisible / engGetVisible) ----
    Status set_visible(bool visible);
    Status get_visible(bool* visible);

    ~MatlabEngine();

private:
    MatlabEngine() = default;

    // open 后按 MATLAB 版本设置语句输入编码(UTF-8 vs 系统 ACP)
    void detect_input_encoding();

    bool runtime_loaded_ = false;
    void* engine_ = nullptr;  // Engine*(不透明)
    std::string root_;        // 定位到的 <matlabroot>
    // 语句输入编码:R2020a(9.8)起 MATLAB 源码默认 UTF-8,之前为系统 ACP。
    // open 后按 version 自动探测;mx* 通道始终是系统 ACP。
    bool utf8_input_ = true;
    // R2025b 实测:任何会话 close 之后,同进程内 engOpen/engOpenSingleUse
    // 永久失败(等待重试无效)—— engine 库限制,只能重启进程
    bool reopen_blocked_ = false;
    // 打开前已有 automation server → 附着模式,close 只断开
    bool attached_ = false;
};

}  // namespace matcli

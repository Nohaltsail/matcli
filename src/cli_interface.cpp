#include "matcli/cli_interface.h"

#include <io.h>
#include <windows.h>

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace matcli {

namespace {

// ---------------------------------------------------------------------------
// 命令帮助表:总览(--help)列 summary,单命令 help 列 details/examples
// ---------------------------------------------------------------------------
struct CommandInfo {
    const char* name;
    const char* usage;    // 参数部分(不含命令名)
    const char* summary;  // 一行简介(--help 列表用)
    const char* details;  // 详细说明(单命令 --help)
    const char* examples; // 示例(单命令 --help)
};

const CommandInfo kCommands[] = {
    {"status", "",
     "检查 MATLAB 运行时/automation server/会话状态(不启动 MATLAB)",
     "按真实加载路径探测 libeng.dll/libmx.dll,搜索顺序:\n"
     "  1. MATCLI_MATLAB_ROOT\\bin\\win64\n"
     "  2. PATH\n"
     "  3. C:\\Program Files\\MATLAB\\* / D:\\MATLAB\\* / D:\\Matlab* 等(取最新)\n"
     "同时通过 COM 探测已运行的 MATLAB automation server(不启动),并报告\n"
     "当前进程的会话状态(started/attached/not open)。\n"
     "退出码:0=运行时可用,1=不可用 —— 可在脚本中探测环境。",
     "  matcli status\n"
     "  matcli status && matcli eval \"disp(1)\""},

    {"open", "[--single-use | --attach] [start_cmd]",
     "启动或附着 MATLAB 引擎会话(交互模式内常驻复用)",
     "默认启动隐藏的 MATLAB 引擎进程,首次启动需 10-60 秒。\n"
     "eval/get/put/feval 等在无会话时会自动 open,本命令用于显式控制。\n"
     "若打开前已存在 automation server,engOpen 会复用它(工作区共享,\n"
     "close 时只断开不关闭 —— 不会误杀你开着的 MATLAB)。\n"
     "选项:\n"
     "  --single-use    engOpenSingleUse 独占进程:close 后立即退出\n"
     "  --attach        显式附着到已运行的 MATLAB(等价 attach 命令)\n"
     "注意:自建会话 close 之后同一进程内无法再 open(engine 库限制);\n"
     "一次性命令每条独立进程,不受影响",
     "  matcli open\n"
     "  printf 'open --attach\\neval disp(pwd)\\nexit\\n' | matcli -i"},

    {"attach", "",
     "附着到已运行的 MATLAB automation server(共享其工作区)",
     "用 COM(GetActiveObject)探测运行中的 MATLAB;找到则 engOpen 复用\n"
     "同一 automation server:读写它的工作区、操作已打开的 Simulink 模型。\n"
     "前提:目标 MATLAB 里执行过(or startup.m 里配置)\n"
     "  enableservice('AutomationServer', true)\n"
     "普通 GUI MATLAB 默认不开启该服务。附着会话 close 只断开,\n"
     "MATLAB 保持运行。多实例时只能连到第一个 automation server。",
     "  matcli attach\n"
     "  printf 'attach\\neval disp(pwd)\\nclose\\nexit\\n' | matcli -i"},

    {"close", "",
     "关闭(或断开)当前 MATLAB 引擎会话",
     "自建会话 → engClose 关闭;附着会话 → 只断开连接,MATLAB 保持运行。\n"
     "注意 R2025b 实测:自建会话 close 之后同一进程内无法再 open\n"
     "(engine 库限制);进程退出时会话自动断开,一次性命令无需 close。",
     "  printf 'open\\neval a=1\\nclose\\nexit\\n' | matcli -i"},

    {"eval", "<statement...>",
     "执行 MATLAB 语句并打印捕获的回显输出",
     "所有参数用空格拼接成一条语句,交给 engEvalString 执行,\n"
     "MATLAB 的命令行回显(engOutputBuffer 捕获,上限 1MB)被打印。\n"
     "要看输出:去掉分号或用 disp()/fprintf()。\n"
     "会话未打开时自动 open。\n"
     "Simulink 全部流程(new_system/add_block/add_line/sim...)\n"
     "都是 MATLAB 命令,直接写进 eval 即可,无需单独命令。",
     "  matcli eval \"disp(sqrt(4))\"\n"
     "  matcli eval \"x=linspace(0,pi,5)\"     % 无分号显示 x\n"
     "  matcli eval \"new_system('d'); add_block('simulink/Sources/Sine Wave','d/s'); sim('d')\""},

    {"get", "<varname>",
     "读取 MATLAB 工作区变量,按文本打印",
     "变量类型 → 文本形式:\n"
     "  double 标量    3.14\n"
     "  char 字符串    hello world\n"
     "  double 矩阵    [1 2; 3 4](列分隔空格,行分隔分号)\n"
     "其他类型(logical/cell/struct...)报错,可用 eval 自行格式化。\n"
     "会话未打开时自动 open。",
     "  matcli put a \"1 2; 3 4\"\n"
     "  matcli get a\n"
     "  printf 'eval s=\\'hi\\'\\nget s\\nexit\\n' | matcli -i"},

    {"put", "<varname> <value...>",
     "写入 MATLAB 工作区变量",
     "value 的类型自动推断:\n"
     "  全部由 数字/./,/;/空格/+/-/e 组成 → double 矩阵\n"
     "  (空格或逗号分列,分号分行)\n"
     "  否则 → char 字符串\n"
     "会话未打开时自动 open。",
     "  matcli put a \"1 2 3\"        % 1x3 向量\n"
     "  matcli put m \"1 2; 3 4\"     % 2x2 矩阵\n"
     "  matcli put x 3.14           % 标量\n"
     "  matcli put s \"hello world\"  % 字符串"},

    {"who", "",
     "列出工作区变量名(紧凑格式,执行 who 并回显)",
     "与 whos 的区别:只列名字,不带大小/类型信息。\n"
     "会话未打开时自动 open(注意:一次性调用是新会话,工作区\n"
     "为空;要在已有变量上用 who,请走交互模式/管道)。",
     "  printf 'put a 1,2,3\\nwho\\nexit\\n' | matcli -i"},

    {"whos", "",
     "列出 MATLAB 工作区变量(在会话内执行 whos 并回显)",
     "会话未打开时自动 open(注意:一次性调用是新会话,工作区\n"
     "为空;要在已有变量上用 whos,请走交互模式/管道)。",
     "  printf 'put a 1,2,3\\nwhos\\nexit\\n' | matcli -i"},

    {"feval", "<fn> [args...]",
     "调用 MATLAB 函数并显示返回值(feval 通道)",
     "等价于在 MATLAB 里执行 fn(args...),结果自动显示\n"
     "(无返回值的函数静默执行,报错则回显错误信息)。\n"
     "参数类型自动推断:\n"
     "  数字          → 数值字面量     feval sin 0.5\n"
     "  '...' 单引号  → 字符串字面量   feval sprintf '%s' hi\n"
     "  合法标识符    → 工作区变量名   feval plus a b\n"
     "  其他          → 字符串字面量   feval disp hello-world\n"
     "注意:参数是\"值\"不是\"表达式\"—— pi/2、2*pi 这类表达式不会被求值\n"
     "(会被当作字符串传给函数)。需要表达式时请用 eval:\n"
     "  matcli eval \"disp(sin(pi/2))\"\n"
     "bash 引号穿透:确保 MATLAB 收到单引号要写 \"'%s'\"。\n"
     "会话未打开时自动 open。",
     "  matcli feval sqrt 2\n"
     "  matcli feval sin 0.5\n"
     "  matcli feval disp \"'hello'\"\n"
     "  matcli eval \"disp(sin(pi/2))\"      % 表达式用 eval\n"
     "  printf \"feval magic 3\\nexit\\n\" | matcli -i"},

    {"run", "<file.m>",
     "读取 .m 文件内容并作为脚本执行",
     "文件内容整体交给 eval 执行,等价于在 MATLAB 命令行跑这个\n"
     "脚本;多行/for-end 块/注释均可。\n"
     "会话未打开时自动 open。",
     "  matcli run script.m\n"
     "  printf 'run big_job.m\\nexit\\n' | matcli -i"},

    {"clear", "[varname...]",
     "清空工作区变量(clearvars)",
     "不带参数 → 清空全部工作区变量;带参数 → 只清除指定变量\n"
     "(clearvars 不影响断点/全局变量,比 clear 安全)。\n"
     "会话未打开时自动 open。",
     "  matcli clear a b\n"
     "  printf 'put a 1\\nclear\\nwhos\\nexit\\n' | matcli -i"},

    {"save", "<file.mat> [varname...]",
     "保存工作区变量到 MAT 文件",
     "不带变量名 → 保存整个工作区;\n"
     "带变量名 → 只保存指定变量。\n"
     "会话未打开时自动 open。",
     "  matcli save data.mat\n"
     "  printf 'put a 1\\nput b 2\\nsave d.mat a\\nexit\\n' | matcli -i"},

    {"load", "<file.mat> [varname...]",
     "从 MAT 文件载入变量到工作区",
     "不带变量名 → 载入文件全部变量;\n"
     "带变量名 → 只载入指定变量。载入的变量名会回显。\n"
     "会话未打开时自动 open。",
     "  matcli load data.mat\n"
     "  printf 'load d.mat a\\nget a\\nexit\\n' | matcli -i"},

    {"cd", "[dir]",
     "查看/切换 MATLAB 当前目录",
     "不带参数 → 显示当前目录(pwd);\n"
     "带参数 → 切换目录(cd)。\n"
     "路径建议用正斜杠或双反斜杠(matcli 的 \\ 是转义符,且\n"
     "MATLAB 在 Windows 上接受正斜杠):\n"
     "  推荐   cd \"D:/work/data\"\n"
     "  也可   cd \"D:\\\\work\\\\data\"(bash 里写四个反斜杠)\n"
     "会话未打开时自动 open。",
     "  matcli cd\n"
     "  matcli cd \"D:/work/data\"\n"
     "  printf 'cd /tmp\\npwd\\nexit\\n' | matcli -i"},

    {"pwd", "",
     "显示 MATLAB 当前目录",
     "等价于 cd 不带参数。会话未打开时自动 open。",
     "  matcli pwd"},

    {"dir", "[pattern]",
     "列出 MATLAB 当前目录内容",
     "不带参数 → 列出当前目录;带参数 → 按通配符过滤\n"
     "(如 dir *.m)。等价于在 MATLAB 里执行 dir。\n"
     "会话未打开时自动 open。",
     "  matcli dir\n"
     "  matcli dir *.m"},

    {"which", "<name>",
     "定位函数/文件的完整路径",
     "MATLAB which 的包装:显示 name 解析到的文件位置,\n"
     "找不到则回显 not found。\n"
     "会话未打开时自动 open。",
     "  matcli which sqrt\n"
     "  matcli which myfunc"},

    {"type", "<name>",
     "打印函数/文件内容(MATLAB type;cat 为别名)",
     "显示 name 的源文件内容,便于查看脚本/函数。\n"
     "别名 cat(与 shell cat 不同,走 MATLAB 读取):在启用透明加密\n"
     "的机器上,MATLAB 写的文本用 shell 读到可能是密文,用本命令读明文。\n"
     "会话未打开时自动 open。",
     "  matcli type myfunc.m\n"
     "  matcli cat output.txt"},

    {"ver", "",
     "显示 MATLAB 版本与安装根目录",
     "回显 MATLAB version 和 matlabroot,用于确认连到的\n"
     "是哪个 MATLAB。会话未打开时自动 open。",
     "  matcli ver\n"
     "  printf 'open\\nver\\nexit\\n' | matcli -i"},

    {"visible", "[on|off]",
     "查询/设置 MATLAB 引擎窗口可见性",
     "不带参数(或 get)→ 显示当前可见性(engGetVisible)。\n"
     "  on   显示 MATLAB 引擎窗口(engSetVisible,便于调试)\n"
     "  off  隐藏(默认状态)\n"
     "会话未打开时自动 open。",
     "  matcli visible\n"
     "  matcli visible on"},

    {"version", "",
     "显示 matcli 版本与封装的 Engine API 清单",
     "封装的 C 版 Engine API(全部 9 个):\n"
     "  engOpen engOpenSingleUse engClose engEvalString engOutputBuffer\n"
     "  engGetVariable engPutVariable engSetVisible engGetVisible\n"
     "(mx* 系列在 get/put 内部使用)。",
     "  matcli version"},

    {"help", "[command]",
     "显示帮助:总览或某命令的详细说明",
     "等价形式:matcli help <cmd> / matcli <cmd> --help / -h,\n"
     "交互模式内同样可用。",
     "  matcli help\n"
     "  matcli help eval\n"
     "  matcli eval --help"},

    {"exit", "",
     "退出交互模式(仅交互模式有效)",
     "交互模式下结束会话并退出;EOF(Ctrl-Z / Ctrl-D)同效。\n"
     "一次性命令行里使用会报错。",
     "  printf 'eval disp(1)\\nexit\\n' | matcli -i"},
};

const CommandInfo* find_command(const std::string& name) {
    for (const auto& c : kCommands)
        if (name == c.name) return &c;
    return nullptr;
}

std::string join_args(const std::vector<std::string>& args, size_t from = 0) {
    std::string s;
    for (size_t i = from; i < args.size(); ++i) {
        if (i > from) s += " ";
        s += args[i];
    }
    return s;
}

MatlabEngine::Status ensure_open() {
    auto& eng = MatlabEngine::instance();
    if (eng.is_open()) return {true, ""};
    return eng.open();
}

// MATLAB 单引号字符串字面量(内部 ' 转义为 '')
std::string mat_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        out += c;
        if (c == '\'') out += '\'';
    }
    out += '\'';
    return out;
}

// 是否为合法 MATLAB 标识符(变量名)
bool is_identifier(const std::string& s) {
    if (s.empty()) return false;
    if (!isalpha((unsigned char)s[0]) && s[0] != '_') return false;
    for (char c : s)
        if (!isalnum((unsigned char)c) && c != '_') return false;
    return true;
}

// feval 参数 → MATLAB 表达式:'...' → 字符串;数字 → 字面量;
// 标识符 → 变量名;其余 → 字符串字面量
std::string feval_arg(const std::string& tok) {
    if (tok.size() >= 2 && tok.front() == '\'' && tok.back() == '\'')
        return mat_quote(tok.substr(1, tok.size() - 2));
    if (!tok.empty()) {
        char* end = nullptr;
        strtod(tok.c_str(), &end);
        if (end && *end == '\0') return tok;
    }
    if (is_identifier(tok)) return tok;
    return mat_quote(tok);
}

// eval 类命令:打印回显并保证结尾换行
void print_output(const std::string& out) {
    std::cout << out;
    if (!out.empty() && out.back() != '\n') std::cout << "\n";
}

}  // namespace

// ---------------------------------------------------------------------------
// 命令解析:空白分词、双引号成组、反斜杠转义下一字符
// ---------------------------------------------------------------------------
std::vector<std::string> CliInterface::parse_command(const std::string& command) {
    std::vector<std::string> tokens;
    std::string cur;
    bool has_token = false;
    bool in_quote = false;
    bool escaped = false;

    for (char c : command) {
        if (escaped) {
            cur += c;
            has_token = true;
            escaped = false;
            continue;
        }
        if (c == '\\') {
            escaped = true;  // 转义下一字符(README:bash 侧 \\ 折叠坑)
            continue;
        }
        if (in_quote) {
            if (c == '"')
                in_quote = false;
            else
                cur += c;
            continue;
        }
        if (c == '"') {
            in_quote = true;
            has_token = true;
            continue;
        }
        if (c == ' ' || c == '\t') {
            if (has_token) {
                tokens.push_back(cur);
                cur.clear();
                has_token = false;
            }
            continue;
        }
        cur += c;
        has_token = true;
    }
    if (escaped) {  // 行尾孤立反斜杠按字面量
        cur += '\\';
        has_token = true;
    }
    if (has_token) tokens.push_back(cur);
    return tokens;
}

// ---------------------------------------------------------------------------
// 命令分发
// ---------------------------------------------------------------------------
MatlabEngine::Status CliInterface::execute(const std::string& command) {
    auto tokens = parse_command(command);
    if (tokens.empty()) return {true, ""};
    const std::string cmd = tokens[0];
    std::vector<std::string> args(tokens.begin() + 1, tokens.end());
    auto& eng = MatlabEngine::instance();

    // matcli <cmd> --help / -h → 单命令详细帮助
    if (!args.empty() && (args[0] == "--help" || args[0] == "-h"))
        return show_command_help(cmd);

    if (cmd == "status") {
        auto st = eng.load_runtime();
        std::cout << "runtime: " << (st.ok ? "OK" : "NOT FOUND") << "\n";
        if (st.ok) {
            std::cout << "  matlab root: " << eng.matlab_root() << "\n";
        } else {
            std::cout << st.msg << "\n";
        }
        std::cout << "automation server: "
                  << (MatlabEngine::automation_server_present() ? "detected"
                                                                : "not detected")
                  << "\n";
        std::cout << "session: "
                  << (eng.is_open() ? (eng.is_attached() ? "attached" : "started")
                                    : "not open")
                  << "\n";
        return {st.ok, st.ok ? "" : "MATLAB runtime not available (details above)"};
    }

    if (cmd == "open") {
        bool single_use = false;
        bool do_attach = false;
        std::vector<std::string> rest;
        for (const auto& a : args) {
            if (a == "--single-use")
                single_use = true;
            else if (a == "--attach")
                do_attach = true;
            else if (!a.empty() && a[0] == '-')
                return {false, "open: unknown option '" + a + "' (see: matcli open --help)"};
            else
                rest.push_back(a);
        }
        if (do_attach) return eng.attach();
        return single_use ? eng.open_single_use(join_args(rest)) : eng.open(join_args(rest));
    }

    if (cmd == "attach") return eng.attach();

    if (cmd == "close") return eng.close();

    if (cmd == "eval") {
        if (args.empty())
            return {false, "eval: missing statement (see: matcli eval --help)"};
        auto st = ensure_open();
        if (!st.ok) return st;
        std::string out;
        st = eng.eval(join_args(args), &out);
        if (!st.ok) return st;
        print_output(out);
        return {true, ""};
    }

    if (cmd == "get") {
        if (args.empty())
            return {false, "get: missing variable name (see: matcli get --help)"};
        if (args.size() > 1)
            return {false, "get: takes exactly one variable name"};
        auto st = ensure_open();
        if (!st.ok) return st;
        std::string val;
        st = eng.get_var(args[0], &val);
        if (!st.ok) return st;
        std::cout << val << "\n";
        return {true, ""};
    }

    if (cmd == "put") {
        if (args.empty())
            return {false, "put: missing variable name (see: matcli put --help)"};
        if (args.size() < 2)
            return {false, "put: missing value (see: matcli put --help)"};
        auto st = ensure_open();
        if (!st.ok) return st;
        return eng.put_var(args[0], join_args(args, 1));
    }

    if (cmd == "whos") {
        auto st = ensure_open();
        if (!st.ok) return st;
        std::string out;
        st = eng.eval("whos", &out);
        if (!st.ok) return st;
        print_output(out);
        return {true, ""};
    }

    // eval 包装类命令(who/clear/cd/pwd/dir/which/type/ver):
    // 语句由 matcli 拼好,经官方 engEvalString 通道执行并回显
    auto eval_wrap = [&](const std::string& stmt,
                         const std::string& okmsg = "") -> MatlabEngine::Status {
        auto st = ensure_open();
        if (!st.ok) return st;
        std::string out;
        st = eng.eval(stmt, &out);
        if (!st.ok) return st;
        print_output(out);
        return {true, okmsg};
    };

    if (cmd == "who") return eval_wrap("who");

    if (cmd == "clear") {
        if (args.empty()) return eval_wrap("clearvars", "workspace cleared");
        return eval_wrap("clearvars " + join_args(args), "variables cleared");
    }

    if (cmd == "cd") {
        if (args.empty()) return eval_wrap("disp(pwd)");
        return eval_wrap("cd(" + mat_quote(join_args(args)) + ")", "cwd changed");
    }

    if (cmd == "pwd") return eval_wrap("disp(pwd)");

    if (cmd == "dir") return eval_wrap(args.empty() ? "dir" : "dir(" + mat_quote(join_args(args)) + ")");

    if (cmd == "which") {
        if (args.empty())
            return {false, "which: missing name (see: matcli which --help)"};
        return eval_wrap("which(" + mat_quote(args[0]) + ")");
    }

    if (cmd == "type" || cmd == "cat") {
        if (args.empty())
            return {false, "type: missing name (see: matcli type --help)"};
        return eval_wrap("type(" + mat_quote(args[0]) + ")");
    }

    if (cmd == "ver") return eval_wrap("disp(version), disp(matlabroot)");

    if (cmd == "save") {
        if (args.empty())
            return {false, "save: missing file (see: matcli save --help)"};
        std::string stmt = "save(" + mat_quote(args[0]);
        for (size_t i = 1; i < args.size(); ++i) stmt += "," + mat_quote(args[i]);
        stmt += ")";
        return eval_wrap(stmt, "saved to " + args[0]);
    }

    if (cmd == "load") {
        if (args.empty())
            return {false, "load: missing file (see: matcli load --help)"};
        std::string stmt = "load(" + mat_quote(args[0]);
        for (size_t i = 1; i < args.size(); ++i) stmt += "," + mat_quote(args[i]);
        stmt += ")";
        return eval_wrap(stmt, "loaded from " + args[0]);
    }

    if (cmd == "feval") {
        if (args.empty())
            return {false, "feval: missing function name (see: matcli feval --help)"};
        // feval('fn', arg1, ...) 不加分号 → 结果自动回显(ans = ...);
        // MATLAB 错误文本也会进入输出缓冲
        std::string stmt = "feval(" + mat_quote(args[0]);
        for (size_t i = 1; i < args.size(); ++i)
            stmt += ", " + feval_arg(args[i]);
        stmt += ")";
        return eval_wrap(stmt);
    }

    if (cmd == "visible") {
        auto st = ensure_open();
        if (!st.ok) return st;
        if (args.empty() || args[0] == "get" || args[0] == "status") {
            bool v = false;
            st = eng.get_visible(&v);
            if (!st.ok) return st;
            std::cout << (v ? "visible: on" : "visible: off") << "\n";
            return {true, ""};
        }
        if (args[0] == "on" || args[0] == "show") return eng.set_visible(true);
        if (args[0] == "off" || args[0] == "hide") return eng.set_visible(false);
        return {false, "visible: expected 'on' or 'off' (see: matcli visible --help)"};
    }

    if (cmd == "run") {
        if (args.empty())
            return {false, "run: missing file (see: matcli run --help)"};
        std::ifstream f(args[0], std::ios::binary);
        if (!f) return {false, "run: cannot open file: " + args[0]};
        std::ostringstream ss;
        ss << f.rdbuf();
        auto st = ensure_open();
        if (!st.ok) return st;
        std::string out;
        st = eng.eval(ss.str(), &out);
        if (!st.ok) return st;
        print_output(out);
        return {true, ""};
    }

    if (cmd == "version") {
        std::cout << "matcli 1.3.0 - MATLAB Engine C API CLI wrapper\n"
                     "engine API: engOpen engOpenSingleUse engClose engEvalString\n"
                     "            engOutputBuffer engGetVariable engPutVariable\n"
                     "            engSetVisible engGetVisible\n";
        return {true, ""};
    }

    if (cmd == "help") {
        if (args.empty()) {
            show_help();
            return {true, ""};
        }
        return show_command_help(args[0]);
    }

    if (cmd == "exit" || cmd == "quit")
        return {false, "'exit' is only meaningful in interactive mode"};

    return {false, "unknown command '" + cmd + "' (see: matcli help)"};
}

// ---------------------------------------------------------------------------
// 帮助
// ---------------------------------------------------------------------------
void CliInterface::show_help() {
    std::cout << "matcli - MATLAB Engine CLI(把 MATLAB/Simulink 变成可脚本化的命令行工具)\n"
                 "\n"
                 "用法:\n"
                 "  matcli <command> [args...]      一次性命令(无会话时自动启动 MATLAB)\n"
                 "  matcli -i | matcli              交互模式(stdin 管道喂脚本,会话常驻)\n"
                 "  matcli <command> --help         查看某命令的参数与详细说明\n"
                 "  matcli help <command>           同上\n"
                 "\n"
                 "命令:\n";
    for (const auto& c : kCommands) {
        std::string left = std::string("  ") + c.name;
        if (c.usage && *c.usage) left += std::string(" ") + c.usage;
        if (left.size() < 38)
            left += std::string(38 - left.size(), ' ');
        else
            left += "  ";
        std::cout << left << c.summary << "\n";
    }
    std::cout << "\n"
                 "交互模式:\n"
                 "  逐行读取 stdin,'exit' 或 EOF 退出;会话常驻,多条命令复用同一 MATLAB。\n"
                 "  printf 'put a 1,2,3\\neval disp(sum(a))\\nexit\\n' | matcli -i\n"
                 "\n"
                 "MATLAB 定位: MATCLI_MATLAB_ROOT 环境变量 → PATH → Program Files\\MATLAB\\*(取最新)\n";
}

MatlabEngine::Status CliInterface::show_command_help(const std::string& name) {
    const CommandInfo* c = find_command(name);
    if (!c) return {false, "no such command: " + name + " (see: matcli help)"};
    std::string usage = std::string("Usage: matcli ") + c->name;
    if (c->usage && *c->usage) usage += std::string(" ") + c->usage;
    std::cout << usage << "\n\n" << c->summary << "\n\n" << c->details << "\n"
              << "Examples:\n" << c->examples << "\n";
    return {true, ""};
}

// ---------------------------------------------------------------------------
// 交互模式(管道喂脚本的关键路径)
// ---------------------------------------------------------------------------
void CliInterface::interactive_mode() {
    std::cout << "matcli 1.3.0 interactive mode - type 'help' for commands, 'exit' to quit\n";
    bool tty = _isatty(_fileno(stdin)) != 0;
    if (tty) std::cout << "matcli> " << std::flush;

    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto tokens = parse_command(line);
        if (!tokens.empty()) {
            const std::string& first = tokens[0];
            if (first == "exit" || first == "quit") break;
            auto st = execute(line);
            if (!st.ok)
                std::cerr << "Error: " << st.msg << "\n";
            else if (!st.msg.empty())
                std::cout << "Success: " << st.msg << "\n";
        }
        std::cout.flush();
        std::cerr.flush();
        if (tty) std::cout << "matcli> " << std::flush;
    }
    // 在 CRT 正常阶段显式关会话(静态析构阶段 engClose 会崩,实测)
    MatlabEngine::instance().close();
}

}  // namespace matcli

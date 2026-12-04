#include "matcli/cli_interface.h"

#include <windows.h>

#include <iostream>
#include <string>

int main(int argc, char* argv[]) {
    // 控制台走 UTF-8:帮助文本为 UTF-8 源码字面量,
    // MATLAB 回显已在引擎边界做过 ACP(GBK)→UTF-8 转换
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    // 无参数 / -i / --interactive → 交互模式(stdin 管道同路径)
    if (argc <= 1) {
        matcli::CliInterface::interactive_mode();
        return 0;
    }

    const std::string first = argv[1];
    if (first == "-i" || first == "--interactive") {
        matcli::CliInterface::interactive_mode();
        return 0;
    }
    // matcli --help 总览 / matcli help [command] / matcli help <cmd> 详情
    if (first == "--help" || first == "-h" || first == "help") {
        if (argc > 2) {
            auto st = matcli::CliInterface::show_command_help(argv[2]);
            return st.ok ? 0 : 1;
        }
        matcli::CliInterface::show_help();
        return 0;
    }
    if (first == "--version" || first == "-V") {
        auto st = matcli::CliInterface::execute("version");
        return st.ok ? 0 : 1;
    }

    // 其余:一次性命令 —— argv 拼接后交给 execute(对齐 guicli main 的做法)
    std::string command;
    for (int i = 1; i < argc; ++i) {
        if (i > 1) command += " ";
        command += argv[i];
    }

    auto result = matcli::CliInterface::execute(command);
    // 显式关闭会话:静态析构阶段调 engClose 会崩(实测),必须在 CRT 正常阶段关
    matcli::MatlabEngine::instance().close();
    if (!result.ok) {
        if (!result.msg.empty()) std::cerr << "Error: " << result.msg << "\n";
        return 1;
    }
    if (!result.msg.empty()) std::cout << "Success: " << result.msg << "\n";
    return 0;
}

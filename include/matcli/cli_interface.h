#pragma once

#include <string>
#include <vector>

#include "matcli/matlab_engine.h"

namespace matcli {

/**
 * CLI 命令接口(风格对齐 guicli:Result 协议 + 一次性/交互双模式)
 *
 * 引擎层覆盖 engine.h 全部 9 个官方 C API;以下命令中,eval 系命令
 * 是官方 engEvalString 通道的包装,get/put 走 engGet/PutVariable + mx*。
 *
 * 命令总览(matcli --help 可见):
 *   status / open [--single-use|--attach] / attach / close - 运行时与会话管理
 *   eval / feval / run                          - 执行语句/函数/脚本文件
 *   get / put / who / whos / clear              - 工作区变量
 *   save / load                                 - MAT 文件读写
 *   cd / pwd / dir / which / type(=cat)         - 目录与文件定位
 *   ver / visible [on|off] / version            - MATLAB 信息与窗口
 *   help [command] / exit                       - 帮助 / 退出交互模式
 *
 * 帮助体系:matcli --help 总览;matcli <cmd> --help / -h / matcli help <cmd>
 * 查看单命令的参数与解释(交互模式内同样可用)。
 */
class CliInterface {
public:
    // 解析并执行单条命令(返回码 0=成功,与 guicli Result 协议一致)
    static MatlabEngine::Status execute(const std::string& command);

    static void show_help();

    // 单命令详细帮助(参数/选项/示例);命令不存在时返回错误
    static MatlabEngine::Status show_command_help(const std::string& name);

    // 交互模式:逐行读 stdin(管道喂脚本的关键路径,参考 guicli -i)
    static void interactive_mode();

private:
    // 解析规则(与 guicli 一致):空白分词、双引号成组、
    // 反斜杠转义下一字符(注意 bash 侧 \\ 折叠坑,见 README)
    static std::vector<std::string> parse_command(const std::string& command);
};

}  // namespace matcli

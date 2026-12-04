#include "matcli/matlab_engine.h"

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

namespace matcli {

// ---------------------------------------------------------------------------
// MATLAB C Engine API 函数指针(运行时动态解析)
// 签名来自 <matlabroot>/extern/include/engine.h 与 matrix.h(C ABI)
// ---------------------------------------------------------------------------

typedef void* EngineP;
typedef void* mxArrayP;
typedef size_t MwSize;  // 现代 MATLAB 中 mwSize = size_t(64 位)

typedef EngineP (*engOpen_t)(const char* startcmd);
typedef EngineP (*engOpenSingleUse_t)(const char* startcmd, void* reserved, int* retstat);
typedef int (*engClose_t)(EngineP ep);
typedef int (*engEvalString_t)(EngineP ep, const char* cmd);
typedef int (*engOutputBuffer_t)(EngineP ep, char* buf, int buflen);
typedef mxArrayP (*engGetVariable_t)(EngineP ep, const char* name);
typedef int (*engPutVariable_t)(EngineP ep, const char* name, const mxArrayP pm);
typedef int (*engSetVisible_t)(EngineP ep, bool visible);
typedef int (*engGetVisible_t)(EngineP ep, bool* visible);

typedef mxArrayP (*mxCreateDoubleMatrix_t)(MwSize m, MwSize n, int complex_flag);
typedef mxArrayP (*mxCreateString_t)(const char* str);
typedef void (*mxDestroyArray_t)(mxArrayP pm);
typedef double* (*mxGetPr_t)(const mxArrayP pm);
// R2025b 实测:mxIs* 返回 bool(1 字节),typedef 成 int 会读到垃圾高位
typedef bool (*mxIsChar_t)(const mxArrayP pm);
typedef bool (*mxIsDouble_t)(const mxArrayP pm);
typedef MwSize (*mxGetM_t)(const mxArrayP pm);
typedef MwSize (*mxGetN_t)(const mxArrayP pm);
typedef int (*mxGetString_t)(const mxArrayP pm, char* buf, MwSize buflen);
typedef const char* (*mxGetClassName_t)(const mxArrayP pm);

namespace {

HMODULE g_eng_mod = nullptr;
HMODULE g_mx_mod = nullptr;
bool g_runtime_ok = false;

engOpen_t p_engOpen = nullptr;
engOpenSingleUse_t p_engOpenSingleUse = nullptr;  // 可选:个别版本未导出
engClose_t p_engClose = nullptr;
engEvalString_t p_engEvalString = nullptr;
engOutputBuffer_t p_engOutputBuffer = nullptr;
engGetVariable_t p_engGetVariable = nullptr;
engPutVariable_t p_engPutVariable = nullptr;
engSetVisible_t p_engSetVisible = nullptr;
engGetVisible_t p_engGetVisible = nullptr;

mxCreateDoubleMatrix_t p_mxCreateDoubleMatrix = nullptr;
mxCreateString_t p_mxCreateString = nullptr;
mxDestroyArray_t p_mxDestroyArray = nullptr;
mxGetPr_t p_mxGetPr = nullptr;
mxIsChar_t p_mxIsChar = nullptr;
mxIsDouble_t p_mxIsDouble = nullptr;  // 可选:缺失时按数值尝试
mxGetM_t p_mxGetM = nullptr;
mxGetN_t p_mxGetN = nullptr;
mxGetString_t p_mxGetString = nullptr;
mxGetClassName_t p_mxGetClassName = nullptr;  // 可选:仅用于报错信息

// ---- 编码转换:进程内一律 UTF-8,与 MATLAB(系统 ACP,中文 Windows 为 GBK)边界互转 ----

std::string convert(const std::string& s, UINT from, UINT to) {
    if (s.empty()) return s;
    int wlen = MultiByteToWideChar(from, 0, s.data(), (int)s.size(), nullptr, 0);
    if (wlen <= 0) return s;
    std::wstring w((size_t)wlen, L'\0');
    MultiByteToWideChar(from, 0, s.data(), (int)s.size(), &w[0], wlen);
    int len = WideCharToMultiByte(to, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return s;
    std::string out((size_t)len, '\0');
    WideCharToMultiByte(to, 0, w.data(), (int)w.size(), &out[0], len, nullptr, nullptr);
    return out;
}

std::string utf8_to_acp(const std::string& s) { return convert(s, CP_UTF8, CP_ACP); }
std::string acp_to_utf8(const std::string& s) { return convert(s, CP_ACP, CP_UTF8); }

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

template <typename Fn>
bool resolve_fn(HMODULE mod, const char* name, Fn& fn) {
    fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(mod, name)));
    return fn != nullptr;
}

// 把 dir 插到本进程 PATH 最前:MATLAB DLL 的嵌套依赖(libut/tbb/icu...)
// 不继承 LOAD_WITH_ALTERED_SEARCH_PATH,只能靠 PATH 解析(实测 R2025b)
void prepend_path(const std::string& dir) {
    char old[32768];
    GetEnvironmentVariableA("PATH", old, sizeof(old));
    char merged[40000];
    _snprintf(merged, sizeof(merged), "%s;%s", dir.c_str(), old);
    SetEnvironmentVariableA("PATH", merged);
}

// 从指定目录成对加载 libmx + libeng(先 mx 后 eng)
bool load_pair_from_dir(const std::string& dir) {
    std::string eng = dir + "\\libeng.dll";
    std::string mx = dir + "\\libmx.dll";
    if (GetFileAttributesA(eng.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    if (GetFileAttributesA(mx.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    prepend_path(dir);
    HMODULE m = LoadLibraryA(mx.c_str());
    if (!m) return false;
    HMODULE e = LoadLibraryA(eng.c_str());
    if (!e) {
        FreeLibrary(m);
        return false;
    }
    g_mx_mod = m;
    g_eng_mod = e;
    return true;
}

// glob 常见安装位置,倒序(取最新版本)
std::vector<std::string> glob_matlab_roots() {
    std::vector<std::string> roots;
    const char* patterns[] = {
        "C:\\Program Files\\MATLAB\\*",
        "C:\\Program Files (x86)\\MATLAB\\*",
        "C:\\MATLAB\\*",
        "D:\\MATLAB\\*",
        "D:\\Matlab*",  // D:\Matlab-R2025b 这类命名
        "D:\\Program Files\\MATLAB\\*",
    };
    for (const char* pat : patterns) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        std::string base(pat, (size_t)(strrchr(pat, '\\') - pat));  // 去掉尾部 \*
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            std::string name(fd.cFileName);
            if (name == "." || name == "..") continue;
            roots.push_back(base + "\\" + name);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    // R2025b > R2025a > R2024b ... 字母序近似版本序,倒序取最新
    std::sort(roots.begin(), roots.end(), std::greater<std::string>());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    return roots;
}

// put 的数值推断:全部字符属于数字/./,/;/空格/+/-/e 且至少一个数字
bool looks_numeric(const std::string& s) {
    bool has_digit = false;
    for (char c : s) {
        if (isdigit((unsigned char)c)) {
            has_digit = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == ',' || c == ';' || c == '+' || c == '-' ||
            c == '.' || c == 'e' || c == 'E')
            continue;
        return false;
    }
    return has_digit;
}

// 解析 "1 2; 3,4" 形式 → 行列 double;失败返回 false
bool parse_numeric(const std::string& s, std::vector<std::vector<double>>& rows) {
    rows.clear();
    size_t pos = 0;
    while (true) {
        size_t semi = s.find(';', pos);
        std::string rowstr = s.substr(pos, semi == std::string::npos ? std::string::npos
                                                                      : semi - pos);
        std::vector<double> row;
        size_t p = 0;
        while (p < rowstr.size()) {
            while (p < rowstr.size() &&
                   (isspace((unsigned char)rowstr[p]) || rowstr[p] == ','))
                ++p;
            if (p >= rowstr.size()) break;
            size_t start = p;
            while (p < rowstr.size() && !isspace((unsigned char)rowstr[p]) && rowstr[p] != ',')
                ++p;
            std::string tok = rowstr.substr(start, p - start);
            char* end = nullptr;
            double v = strtod(tok.c_str(), &end);
            if (end == nullptr || *end != '\0') return false;
            row.push_back(v);
        }
        if (row.empty()) return false;
        rows.push_back(row);
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    if (rows.empty()) return false;
    size_t cols = rows[0].size();
    for (const auto& r : rows)
        if (r.size() != cols) return false;
    return true;
}

std::string fmt_double(double v) {
    char buf[40];
    snprintf(buf, sizeof(buf), "%.15g", v);
    return buf;
}

// ---- eval 输出捕获(R2025b 实测:engOutputBuffer 失效,改走 evalc 通道)----
// 协议:matcliOut = evalc(用户语句) + matcliErr 错误标志,均为 base workspace
// 变量,经 engGetVariable/mxGetString 取回;名字必须以字母开头(MATLAB
// 标识符不允许下划线开头——实测踩坑)。
const char* kOutVar = "matcliOut";
const char* kErrVar = "matcliErr";

// 一行文本 → MATLAB 单引号字符串字面量(' 转义为 '')
// 注意 0x27 不会出现在 GBK 双字节的第二字节(范围 0x40-0xFE),转义安全
std::string mat_lit(const std::string& line) {
    std::string out = "'";
    for (char c : line) {
        out += c;
        if (c == '\'') out += '\'';
    }
    out += '\'';
    return out;
}

// 按行拆成 cell 字面量:{'l1','l2',...},用于 strjoin(..., char(10))
// 行级拼接保证 % 注释行不会被分号连接吞并
std::string mat_code_cell(const std::string& acp_text) {
    std::string cell = "{";
    bool first = true;
    size_t pos = 0;
    while (true) {
        size_t nl = acp_text.find('\n', pos);
        std::string line = acp_text.substr(pos, nl == std::string::npos
                                                   ? std::string::npos
                                                   : nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!first) cell += ",";
        first = false;
        cell += mat_lit(line);
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    cell += "}";
    return cell;
}

}  // namespace

// 探测已运行的 MATLAB automation server(COM ROT,实测 R2025b 可用)。
// engOpen 在 Windows 上会复用已存在的 automation server —— 打开前探测
// 是否"本来就有",决定该会话是 attached(close 只断开)还是自己启动的。
// 注意:多实例时 GetActiveObject 只返回第一个,暂不支持选择实例。
bool MatlabEngine::automation_server_present() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool co_ok = SUCCEEDED(hr);
    bool present = false;
    CLSID clsid;
    if (SUCCEEDED(CLSIDFromProgID(L"matlab.application", &clsid))) {
        IUnknown* p = nullptr;
        if (SUCCEEDED(GetActiveObject(clsid, nullptr, &p)) && p) {
            present = true;
            p->Release();
        }
    }
    if (co_ok) CoUninitialize();
    return present;
}

MatlabEngine& MatlabEngine::instance() {
    static MatlabEngine inst;
    return inst;
}

// ---------------------------------------------------------------------------
// 动态库加载
// ---------------------------------------------------------------------------
MatlabEngine::Status MatlabEngine::load_runtime() {
    if (g_runtime_ok) return {true, root_};

    std::string searched;

    // 1) MATCLI_MATLAB_ROOT
    char buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableA("MATCLI_MATLAB_ROOT", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::string root = trim(buf);
        searched += "  - MATCLI_MATLAB_ROOT=" + root + "\n";
        if (!root.empty() && load_pair_from_dir(root + "\\bin\\win64")) root_ = root;
    } else {
        searched += "  - MATCLI_MATLAB_ROOT (not set)\n";
    }

    // 2) PATH
    if (!g_eng_mod) {
        HMODULE e = LoadLibraryA("libeng.dll");
        if (e) {
            HMODULE m = LoadLibraryA("libmx.dll");
            if (m) {
                g_eng_mod = e;
                g_mx_mod = m;
                root_ = "(libeng.dll found via PATH)";
            } else {
                FreeLibrary(e);
            }
        }
        searched += "  - PATH\n";
    }

    // 3) 常见安装目录 glob
    if (!g_eng_mod) {
        auto roots = glob_matlab_roots();
        if (roots.empty()) {
            searched += "  - C:\\Program Files\\MATLAB\\* / D:\\Matlab* (no installation found)\n";
        }
        for (const auto& r : roots) {
            searched += "  - " + r + "\n";
            if (load_pair_from_dir(r + "\\bin\\win64")) {
                root_ = r;
                break;
            }
        }
    }

    if (!g_eng_mod || !g_mx_mod) {
        root_.clear();
        return {false,
                "MATLAB Engine runtime (libeng.dll/libmx.dll) not found.\n"
                "Searched:\n" +
                    searched +
                    "Fix: install MATLAB, then either\n"
                    "  - set MATCLI_MATLAB_ROOT=<matlabroot>, or\n"
                    "  - add <matlabroot>\\bin\\win64 to PATH"};
    }

    // 解析全部函数指针(核心必须齐;single-use/isDouble/className 可选)
    std::string missing;
#define RESOLVE(mod, sym) \
    do {                  \
        if (!resolve_fn(mod, #sym, p_##sym)) missing += std::string(" ") + #sym; \
    } while (0)
    RESOLVE(g_eng_mod, engOpen);
    RESOLVE(g_eng_mod, engClose);
    RESOLVE(g_eng_mod, engEvalString);
    RESOLVE(g_eng_mod, engOutputBuffer);
    RESOLVE(g_eng_mod, engGetVariable);
    RESOLVE(g_eng_mod, engPutVariable);
    RESOLVE(g_eng_mod, engSetVisible);
    RESOLVE(g_eng_mod, engGetVisible);
    RESOLVE(g_mx_mod, mxCreateDoubleMatrix);
    RESOLVE(g_mx_mod, mxCreateString);
    RESOLVE(g_mx_mod, mxDestroyArray);
    RESOLVE(g_mx_mod, mxGetPr);
    RESOLVE(g_mx_mod, mxIsChar);
    RESOLVE(g_mx_mod, mxGetM);
    RESOLVE(g_mx_mod, mxGetN);
    RESOLVE(g_mx_mod, mxGetString);
#undef RESOLVE
    resolve_fn(g_eng_mod, "engOpenSingleUse", p_engOpenSingleUse);   // 可选
    resolve_fn(g_mx_mod, "mxIsDouble", p_mxIsDouble);                // 可选
    resolve_fn(g_mx_mod, "mxGetClassName", p_mxGetClassName);        // 可选

    if (!missing.empty()) {
        FreeLibrary(g_eng_mod);
        FreeLibrary(g_mx_mod);
        g_eng_mod = g_mx_mod = nullptr;
        root_.clear();
        return {false, "MATLAB runtime found but incomplete (missing:" + missing +
                           "). Is this a supported MATLAB version?"};
    }

    g_runtime_ok = true;
    runtime_loaded_ = true;
    return {true, root_};
}

// ---------------------------------------------------------------------------
// 会话管理
// ---------------------------------------------------------------------------
MatlabEngine::Status MatlabEngine::open(const std::string& start_cmd) {
    auto st = load_runtime();
    if (!st.ok) return st;
    if (engine_) return {true, "session already open"};
    if (reopen_blocked_)
        return {false,
                "MATLAB engine sessions cannot be re-opened in the same process "
                "after close (engine library limitation) — restart matcli"};
    // 打开前探测:已有 automation server → engOpen 会复用它,记附着模式
    bool had_server = automation_server_present();
    EngineP ep = p_engOpen(start_cmd.empty() ? nullptr : start_cmd.c_str());
    if (!ep) {
        return {false,
                "engOpen failed: MATLAB not started (license/startup problem; "
                "first start can take 10-60 s, retry if timed out)"};
    }
    engine_ = ep;
    attached_ = had_server;
    detect_input_encoding();
    return {true, attached_ ? "attached to running MATLAB session"
                            : "MATLAB session started"};
}

MatlabEngine::Status MatlabEngine::attach() {
    auto st = load_runtime();
    if (!st.ok) return st;
    if (engine_) return {true, attached_ ? "already attached" : "session already open"};
    if (!automation_server_present())
        return {false,
                "no running MATLAB automation server found. In the target "
                "MATLAB run: enableservice('AutomationServer', true)  "
                "(add it to startup.m to persist), then retry 'matcli attach'"};
    auto st2 = open("");
    if (!st2.ok) return st2;
    attached_ = true;
    return {true, "attached to running MATLAB (close will detach, MATLAB keeps running)"};
}

// 探测 MATLAB 版本:R2020a(9.8)起源码语句编码为 UTF-8,之前为系统 ACP
void MatlabEngine::detect_input_encoding() {
    utf8_input_ = true;
    if (!p_engEvalString || !p_engGetVariable) return;
    p_engEvalString(engine_, "matcliVer = version;");
    mxArrayP a = p_engGetVariable(engine_, "matcliVer");
    if (a) {
        char buf[128] = {0};
        if (p_mxIsChar && p_mxIsChar(a)) p_mxGetString(a, buf, sizeof(buf));
        p_mxDestroyArray(a);
        int major = 0, minor = 0;
        if (sscanf(buf, "%d.%d", &major, &minor) == 2)
            utf8_input_ = (major > 9) || (major == 9 && minor >= 8);
    }
    p_engEvalString(engine_, "clear matcliVer");
}

MatlabEngine::Status MatlabEngine::open_single_use(const std::string& start_cmd) {
    auto st = load_runtime();
    if (!st.ok) return st;
    if (engine_) return {false, "a session is already open (close it first)"};
    if (reopen_blocked_)
        return {false,
                "MATLAB engine sessions cannot be re-opened in the same process "
                "after close (engine library limitation) — restart matcli"};
    if (!p_engOpenSingleUse)
        return {false, "engOpenSingleUse not available in this MATLAB runtime"};
    int retstat = 0;
    EngineP ep = p_engOpenSingleUse(start_cmd.empty() ? nullptr : start_cmd.c_str(),
                                    nullptr, &retstat);
    if (!ep)
        return {false,
                "engOpenSingleUse failed (retstat=" + std::to_string(retstat) + ")"};
    engine_ = ep;
    detect_input_encoding();
    return {true, "dedicated MATLAB session started (single-use)"};
}

MatlabEngine::Status MatlabEngine::close() {
    if (!engine_) return {true, "no open session"};
    if (attached_) {
        // 附着会话只断开,绝不 engClose —— 不能关闭用户自己开着的 MATLAB
        engine_ = nullptr;
        attached_ = false;
        return {true, "detached from MATLAB (MATLAB left running)"};
    }
    int rc = p_engClose(engine_);
    engine_ = nullptr;
    reopen_blocked_ = true;  // engine 库限制:close 后同进程不能再 open
    if (rc != 0) return {false, "engClose failed"};
    return {true, "session closed"};
}

bool MatlabEngine::is_open() const {
    return engine_ != nullptr;
}

bool MatlabEngine::is_attached() const {
    return attached_;
}

const std::string& MatlabEngine::matlab_root() const {
    return root_;
}

MatlabEngine::~MatlabEngine() {
    // 故意不在此调 engClose:静态析构发生在 CRT teardown 阶段,实测此时
    // engClose 会段错误。由 main/interactive_mode 正常流程里显式 close;
    // 残留会话随进程退出由 automation MATLAB 自行回收。
}

// ---------------------------------------------------------------------------
// eval
//
// R2025b 实测:engOutputBuffer 注册后永远不填充(diary 也输出乱码),
// 但 evalc→变量→engGetVariable 通道完全正常。因此输出捕获改走:
//   matcliOut = evalc(用户语句);错误时 matcliOut = getReport(e), matcliErr=1
// 兼容旧版 MATLAB:evalc 自 R2010b 起可用,行为一致。
// ---------------------------------------------------------------------------
MatlabEngine::Status MatlabEngine::eval(const std::string& statement, std::string* output) {
    auto st = load_runtime();
    if (!st.ok) return st;
    if (!engine_) return {false, "no open MATLAB session"};

    std::string code = utf8_input_ ? statement : utf8_to_acp(statement);
    std::string wrapped = std::string("clear ") + kOutVar + " " + kErrVar +
                          "; " + kErrVar + " = 0;"
                          "; try, " + kOutVar + " = evalc(strjoin(" +
                          mat_code_cell(code) + ", char(10)));"
                          " catch e, " + kOutVar + " = getReport(e); " + kErrVar +
                          " = 1; end";
    int rc = p_engEvalString(engine_, wrapped.c_str());
    if (rc != 0) return {false, "engEvalString failed (engine session lost?)"};

    // 取回输出文本(mxGetString 给的是 ACP/GBK 字节 → 转 UTF-8)
    std::string out;
    mxArrayP pa = p_engGetVariable(engine_, kOutVar);
    if (pa) {
        if (p_mxIsChar(pa)) {
            size_t len = (size_t)p_mxGetM(pa) * (size_t)p_mxGetN(pa) * 4 + 8;
            std::vector<char> buf(len);
            p_mxGetString(pa, buf.data(), (MwSize)len);
            out = acp_to_utf8(buf.data());
        } else {
            p_mxDestroyArray(pa);
            return {false, "engine protocol error: " + std::string(kOutVar) +
                               " is not char"};
        }
        p_mxDestroyArray(pa);
    }
    // 否则 matcliOut 不存在 = 语句没跑成(如 parse 失败被 catch 前中断)→ 空输出

    // evalc 的返回比实际回显多一个尾部换行,去重
    while (out.size() >= 2 && out[out.size() - 1] == '\n' &&
           out[out.size() - 2] == '\n')
        out.pop_back();

    // 取回错误标志(double 0/1)
    bool is_err = false;
    mxArrayP pe = p_engGetVariable(engine_, kErrVar);
    if (pe) {
        if (p_mxGetPr(pe)) is_err = p_mxGetPr(pe)[0] != 0;
        p_mxDestroyArray(pe);
    }

    // 清理协议变量,不污染用户工作区
    p_engEvalString(engine_, (std::string("clear ") + kOutVar + " " + kErrVar).c_str());

    if (is_err) return {false, out};
    if (output) *output = out;
    return {true, ""};
}

// ---------------------------------------------------------------------------
// 变量读写(engGetVariable / engPutVariable + mx*)
// ---------------------------------------------------------------------------
MatlabEngine::Status MatlabEngine::get_var(const std::string& name, std::string* value) {
    auto st = load_runtime();
    if (!st.ok) return st;
    if (!engine_) return {false, "no open MATLAB session"};

    mxArrayP pa = p_engGetVariable(engine_, name.c_str());
    if (!pa) return {false, "variable '" + name + "' not found in MATLAB workspace"};

    std::string out;
    if (p_mxIsChar(pa)) {
        // 预留 4 倍空间(多字节编码可能膨胀)
        size_t len = (size_t)p_mxGetM(pa) * (size_t)p_mxGetN(pa) * 4 + 8;
        std::vector<char> buf(len);
        if (p_mxGetString(pa, buf.data(), (MwSize)len) != 0) {
            p_mxDestroyArray(pa);
            return {false, "mxGetString failed (string too long?)"};
        }
        out = acp_to_utf8(std::string(buf.data()));
    } else {
        // 数值:仅支持 double
        bool is_double = p_mxIsDouble ? (p_mxIsDouble(pa) != 0) : true;
        double* pr = p_mxGetPr(pa);
        if (!is_double || pr == nullptr) {
            std::string cls = p_mxGetClassName ? p_mxGetClassName(pa) : "unknown";
            p_mxDestroyArray(pa);
            return {false, "variable '" + name + "' has unsupported class '" + cls +
                               "' (supported: char/double)"};
        }
        MwSize m = p_mxGetM(pa), n = p_mxGetN(pa);
        if (m == 1 && n == 1) {
            out = fmt_double(pr[0]);
        } else {
            // 列主序 → 文本 [r1c1 r1c2; r2c1 ...]
            out = "[";
            for (MwSize r = 0; r < m; ++r) {
                if (r) out += "; ";
                for (MwSize c = 0; c < n; ++c) {
                    if (c) out += " ";
                    out += fmt_double(pr[(size_t)c * m + r]);
                }
            }
            out += "]";
        }
    }
    p_mxDestroyArray(pa);
    if (value) *value = out;
    return {true, out};
}

MatlabEngine::Status MatlabEngine::put_var(const std::string& name, const std::string& value) {
    auto st = load_runtime();
    if (!st.ok) return st;
    if (!engine_) return {false, "no open MATLAB session"};

    mxArrayP pa = nullptr;
    std::vector<std::vector<double>> rows;
    if (looks_numeric(value) && parse_numeric(value, rows)) {
        MwSize m = rows.size(), n = rows[0].size();
        pa = p_mxCreateDoubleMatrix(m, n, 0 /* mxREAL */);
        if (pa) {
            double* pr = p_mxGetPr(pa);
            for (MwSize r = 0; r < m; ++r)
                for (MwSize c = 0; c < n; ++c)
                    pr[(size_t)c * m + r] = rows[r][c];
        }
    } else {
        pa = p_mxCreateString(utf8_to_acp(value).c_str());
    }
    if (!pa) return {false, "mxCreate* failed (out of memory?)"};

    int rc = p_engPutVariable(engine_, name.c_str(), pa);
    p_mxDestroyArray(pa);
    if (rc != 0) return {false, "engPutVariable failed"};
    return {true, "variable '" + name + "' set"};
}

// ---------------------------------------------------------------------------
// 引擎窗口可见性(engSetVisible / engGetVisible)
// ---------------------------------------------------------------------------
MatlabEngine::Status MatlabEngine::set_visible(bool visible) {
    auto st = load_runtime();
    if (!st.ok) return st;
    if (!engine_) return {false, "no open MATLAB session"};
    if (p_engSetVisible(engine_, visible) != 0) return {false, "engSetVisible failed"};
    return {true, std::string("engine window ") + (visible ? "visible" : "hidden")};
}

MatlabEngine::Status MatlabEngine::get_visible(bool* visible) {
    auto st = load_runtime();
    if (!st.ok) return st;
    if (!engine_) return {false, "no open MATLAB session"};
    bool v = false;
    if (p_engGetVisible(engine_, &v) != 0) return {false, "engGetVisible failed"};
    if (visible) *visible = v;
    return {true, v ? "visible" : "hidden"};
}

}  // namespace matcli

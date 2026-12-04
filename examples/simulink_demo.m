% simulink_demo.m — matcli Simulink 冒烟用例
%
% 用法(需 MATLAB 带 Simulink):
%   matcli run examples/simulink_demo.m
% 或管道会话(避免重复冷启动):
%   printf 'run examples/simulink_demo.m\nexit\n' | matcli -i
% 想看模型画布:先 matcli visible on(不设则纯后台运行,无需窗口)
%
% 注意(R2025b 实测):脚本内的 print/exportgraphics 可能让本次调用的
% 文本回显丢失(matcli 的 evalc 捕获通道与图形导出交互问题)——
% 产生的 .png/.slx 文件与工作区变量不受影响;要读数值结果请用 matcli get

% 1) 建模型:sine(幅值2) → gain(5) → To Workspace
if bdIsLoaded('matcli_demo'), close_system('matcli_demo', 0); end
new_system('matcli_demo');
open_system('matcli_demo');                          % 画布(需 visible on)
add_block('simulink/Sources/Sine Wave',              'matcli_demo/src');
add_block('simulink/Math Operations/Gain',           'matcli_demo/gain');
add_block('simulink/Sinks/To Workspace',             'matcli_demo/out');

% 2) 设参数(注意参数值都是字符串)
set_param('matcli_demo/src',  'Amplitude',   '2');
set_param('matcli_demo/gain', 'Gain',        '5');
set_param('matcli_demo/out',  'VariableName', 'y');

% 3) 连线(autorouting 自动走线)
add_line('matcli_demo', 'src/1',  'gain/1', 'autorouting', 'on');
add_line('matcli_demo', 'gain/1', 'out/1',  'autorouting', 'on');

% 4) 仿真(纯计算,不需要窗口;StopTime 也是字符串参数)
set_param('matcli_demo', 'StopTime', '2');
r = sim('matcli_demo');

% 5) 结果导出:SimulationOutput 对象不是 double/char,
%    matcli get 读不了 —— 先在 eval 里转数值,再交给 matcli get
y = r.y.Data;                                        % timeseries → 数值向量
t = r.y.Time;                                        % 时间轴(timeseries 字段)
fprintf('samples=%d  first=%g  last=%g\n', numel(y), y(1), y(end));

% 6) 无头绘图导出 PNG(不需要任何人看屏幕)
figure('Visible', 'off');
plot(t, y);
xlabel('t'); ylabel('y = 5*sin(2t)');
print(gcf, '-dpng', 'matcli_demo.png');

% 7) 保存模型
save_system('matcli_demo');                          % → matcli_demo.slx
disp('DONE matcli_demo.slx + matcli_demo.png');

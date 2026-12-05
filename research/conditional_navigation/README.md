# 条件导航离线研究原型

此目录是独立 C++20 原型，只验证抽象图上的条件与操作顺序。它没有接入游戏、读取真实碰撞、验证实际操作范围、加载祀的画几何或替换 Mod。测试中的 `Evidence::verified` 是人工构造的测试前提，不是游戏运行证据。不能把测试通过解释为当前宝箱已能导航。

## 模型

- 事实使用有限值域与 `unknown`，条件支持三值 AND / OR / NOT。未知不等于 false，取反也不会变成 true。
- 节点、移动边都有生效谓词与几何证据。动作有明确入口、出口、前置条件、交互/效果/出口证据与有限赋值效果；赋值会替换旧状态，支持互斥几何，而非不断累加“已经开过”的 ID。所有证据默认未知，只有测试 fixture 显式赋予 verified；漏填证据不能默认放行。
- 搜索状态为 `(当前位置, 假设事实)`。只有实际走到动作入口才可生成解锁后状态。多点谜题需要提供逐点子动作，不能将远处按钮统一假设已按下。
- 任务、背包等外部事实可设为只读；局部动作不能把它们改成完成。到达谜题入口不代表满足任务前置条件。
- 人工操作允许作为正式条件计划的一步。返回 `Found` 且 `conditional=true` 表示所有模型前提已证实，但仍需用户按步骤完成操作；不等于游戏已经打开通路。
- 所有候选已证实通路与已证实人工动作同时参加代价搜索。未知几何、未知条件、未证实效果均不参与已证实计划；因此便宜的未知捷径不会压过能到开关后再过桥的计划。
- 每步记录前后状态、入口/出口和动作索引。`verify_witness` 顺序重放，核对操作发生前位置已到达，并核对效果后脚下节点仍有效。初始观测为只读输入，不会被规划状态覆盖。

结果区分 `Found`、`Unconfirmed`、`NoRouteWithinModel`、`BudgetExceeded`。`Unconfirmed` 表示没有已证实计划，但相关可达候选中存在未知数据；不是对游戏中可达或不可达的断言。`NoRouteWithinModel` 只覆盖提供给原型的图。

## 尚未实现

真实数据解析、几何生成与碰撞证书、空间压缩、运动轨迹采样、到站等待时间、计时和压力维持、消耗品计数、条件效果、任务自动完成、运行时观测对账、跨场景、增量更新与大图性能。计时/压力动作明确返回未确认，不当永久开通处理。此原型不使用未知参考线 fallback。

所有潜在效果几何需要调用者先声明为带条件的节点/边。原型的反向可达剪枝只在这一完整声明图内成立；生产系统若仍缺几何，不得把距离无穷当成游戏无路证明。

## 构建

不修改项目根 CMake、不下载第三方库。使用已配置的 C++20 编译环境：

```powershell
cmake -S research/conditional_navigation -B build/conditional-navigation-research -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/conditional-navigation-research
ctest --test-dir build/conditional-navigation-research --output-on-failure
```

Windows 需先加载 MSVC x64 环境。`tests.cpp` 提供反例回归，覆盖同侧开关、唯一通路人工谜题、对岸开关循环自证、任务未完成/未知、已解谜直通、串联开关、互斥效果、脚下面消失、未知几何、自动平台、单向下落、多操作点顺序、预算、未知捷径与条件路线竞争、未知效果、计时/压力保守处理、三值逻辑、外部事实保护以及被篡改的操作见证。

本机实际验证使用独立 MSVC 构建脚本：

```powershell
./research/conditional_navigation/build.ps1
```

2026-12-04，MSVC C++20 编译成功，23 / 23 个用例通过。日志为 `build/conditional-navigation-research/direct-build.log` 和 `results.log`。CMake 配置在本机两次以 `0xC0000409` 退出，故本次结果来自直接运行测试可执行文件，不声称 CTest 已通过。未运行或修改生产构建、桌面包或游戏。

# 机关控制与通路数据的通用提取研究

本文保留 2026-12-04 的研究和验收基线。2026-12-05 的完整组件发现、能力编译及全场景检查见 [组件能力导航](NAVIGATION_CAPABILITIES.md) 和 [全地图离线审计](NAVIGATION_CAPABILITY_AUDIT.md)；下文的旧支持范围与旧计数不能替代新版验收结果。

2026-12-04。结论：采用“统一采集、关系归一化、按行为适配”，不需要逐地图、逐实例写坐标；目前没有证据表明存在覆盖全部机关且直接返回玩家可通行路线的单一接口。

研究阶段只读取项目、保存的 LevelData、客户端元数据及新导出的安装资源，没有启动客户端或修改运行状态。以下将已读到的值与仅发现声明的候选接口分开记录。随后已将通用采集与关系图接入生产 Mod，接入范围见下节。

## 已接入 Mod 的通用层

- `native/mechanisms/authoring.*` 统一读取带类型的组件属性，保留完整 64 位实体 ID、原始位值、字符串索引、组件、来源文件和数据层。无法解释的字符串或事件保持未解析，不伪造空值或接收对象。
- 场景元数据新增 `mechanism_graph`。所有已有机关类别进入采集；图中区分控制关系、呼梯关系、配对端点、普通依赖、事件及已经解析的移动通路。机关控制线不能作为步行边。
- 不再由后一个组件覆盖前一个组件的目标列表。不同组件的有效引用合并；同一字段的明确高优先级覆盖生效，包括空列表；同层冲突不擅自选值。可支持模板、变体、实例和运行时来源，但当前静态采集仍以实例组件及已识别的进度块为主。
- 普通门和已支持桥的控制关系通过图进入现有条件搜索。先到控制点再使用通路；明确的关门指令、特殊提交／计时条件和冲突不作为普通开门动作。已有门碰撞、任务锁、开闭动画以及沿途路线失效规则继续生效。
- 弹射、绳索、电梯、平台复用通用目标点、停靠点、样条引用读取器。没有已知类别的模板只记录 `movement_hint` 诊断候选，不生成通路：跨图检查发现醚质生成器也使用 `target_position`，不能凭字段名称认定角色可跳。未知行为仍需确认对应组件及含义后添加适配。
- 运行时读取普通开关有效黑板中的 `target / target_list`，用于补充静态实例未包含的继承配置；已观察到的空列表或相互冲突的目标不会继续放行旧控制关系。读取限定为当前场景的已知目标，列表最多 64 项。
- 脚本标记保留 `script_id + slot_id`，使用独立的稳定导航身份；运行时按完整方法签名查找槽位到实体 ID 的只读 getter，实际 ID 不缓存为永久 ID。接口未匹配或实例未加载时保持未解析。
- 全图解析仍在资源工作进程中。游戏回调仍分批采样，保留每批最多 8 个实体和实体之间约 3 毫秒的软预算，不在回调枚举整个场景。新增接口为只读；单次托管调用无法中途抢占。

通用图不会将未解开的事件链变成通路。静态模板默认值的完整解码、脚本实例属性／动作图、运行时 NavMeshLink、压力开关槽位目标、曲线平台、限时桥和画卷等复杂行为仍未完整实现。当前接入为公共数据与关系基础，以及已有行为的导航复用，不代表所有机关都可通行。

新增运行时槽位解析和有效黑板目标读取已编译接入，但本次未启动客户端验证其实际返回数据。离线测试覆盖序列化解析、数据层覆盖、空列表、冲突、事件不产生假通路、通用图到条件寻路以及模拟运行时目标更新。

### 本次离线验收

14 项 CTest 全部通过。重新导出 17 张主地图并对照上一版：原有连接无丢失，原有连接的路径点、停靠按钮、桥面及门阻断体序列化数据均未改变；导航面和三角形数量一致。新增 12 条控制关系，其中包含武陵桥控制对象；有控制关系不等于桥面和运行条件已全部支持。

旧水坝：336 个图节点，317 个实例成功读取属性，432 条关系（包含 293 条事件记录，事件不等于已解析的通路），24 条普通控制关系；122 条已有显示／导航连接保留。其他地图的醚质生成器也带目标坐标，已确认它们仅保留候选信息，不产生错误的弹射路线。

验收文件：`build/mechanism-generic-research/integration/coverage.json` 及逐图 JSON；测试日志：`build/mechanism-generic-research/release-build.log`。新增运行时目标数据的测试使用模拟观测，不能替代实际游戏 getter 的验证。

## 已读到的共同结构

| 需求 | 数据来源 | 覆盖与限制 |
|---|---|---|
| 机关位置与身份 | WorldEntityRegistry、LevelEntityData、运行时 EntityNode | 有实体 ID、模板、位置与旋转；实际交互点可能还需要组件偏移、触发器或挂点。 |
| 控制对象 | 带类型的属性 target / target_list | 可以统一保留实体引用，再按源组件解释为控制对象、配对端点或其他依赖，不能全部当作路。 |
| 移动终点与停靠点 | target_position、rope_end_pos、position_list | 当前提取器已有这些字段；一部分位于实例组件属性，一部分在其他配置块或模板默认值。 |
| 平台路径 | spline_id 和 LevelSplineData | 样条有位置、旋转、closed、knots、keyNodeIndexList、knotProgresses；当前实现只接受部分直线布局。 |
| 生效条件 | progressLockCondition、状态黑板、组件配置 | 可统一保存条件和原始值；不同组件的状态值含义仍需按行为解释。 |
| 原始动作图 | InteractiveTemplateData.GetActionMapRaw、ActionMapAssetRaw.dataMap | 元数据确认有入口，尚未读取并解释实际动作图，不应把接口声明算成完成覆盖。 |

使用现有格式，在保存的旧水坝分块中按实体 ID、模板名与位置交叉校验，解析到 317 条实例记录的组件属性。字段出现次数：target_list 24、target 23、target_position 31、target_state 12、spline_id 16。不是完整地图覆盖率，未统计全部模板默认值、进度块和脚本图。

具体例子：

- 普通按钮 42200020027 的 target_list 指向门 42200020025。
- 呼梯按钮通过 target 指向电梯，target_state 指定停靠层。
- 弹跳蘑菇直接配置三维 target_position。
- 移动平台有 spline_id 和 curve_target_index。
- 彩虹桥的实例包含 use_level_event_attack=true、level_event_id_attack="Rainbow_1"。因此控制流程可能经事件与脚本中转，不一定存在简单的 target_list。

属性取值保留类型和原始引用。字符串特殊索引 0xfffffffe 本轮没有解释，保留未解析；不填成空字符串后当作确定结果。

## 更通用的导航与脚本入口

客户端元数据确认以下结构存在，但本轮没有调用它们的运行时 getter：

1. NavMeshMoveableSurface 有 navmeshDataPath、linkDataList、runtimeLinkData、dataInstance、snapLink 和 snapExtent，提供移动导航面及运行时连接的候选入口。
2. UnityEngine.AI.NavMeshLink / NavMeshLinkData 有起终端左右边界、双向标记、区域、代价及 agentTypeID；NavMeshLinkInstance 有 valid。它们可以提供连接几何和有效性，仍要核对适用角色、所属机关和世界变换。
3. EntityManager 有 TryGetScriptEntityLogicIdBySlotId 和反向接口；注册表保存 scriptIdGlobal + slotId。可用来关联脚本标记与真实实例，而非因 entity_id 为空就永久丢弃。
4. 压力开关配置有 targetEntities 与 targetSlotIds，说明引用形式不局限于 target_list。
5. InteractiveDynamicAINavComponent、模型状态机的 MVSCAINavMeshCtrlBehaviorData 和 NavMeshHandler 保存动态障碍／烘焙控制及所属实体。可调查模型状态与导航变化的关系，不能仅凭 AI 导航标记推断玩家必然可过。

本轮用原生资源工具重新导出四个预制体：

| 预制体 | 本次文件内的移动导航面 |
|---|---|
| int_rainbow_mushroom_15m_postmodel | 1 个，snapLink 开启，静态 linkDataList 为空 |
| int_bridge_wuling_90_postmodel | 未发现该组件 |
| int_jinlong_movingfloor_postmodel | 未发现该组件 |
| int_move_bamboo_postmodel | 未发现该组件；有挂点列表 |

这是这四个文件内已解码对象的结果，不排除运行时生成的组件、其他引用资源或其他变体。彩虹桥即便有导航面，静态连接列表仍为空，说明不能只找静态 NavMeshLink 列表就宣称通用连接提取完成。

## 接入前代码的主要限制

- native/assets/connections.cpp 的 properties 已能遍历带类型的属性，却只保留少数命名字段，并把不同组件的引用合并到单个 targets 容器，丢失来源和语义。
- connect 目前只输出指定组合，例如开关到门、绳梯端点配对、呼梯按钮到电梯。其他已存在的实体引用没有统一关系图承接。
- load_connections 按机关类别过滤，画卷等 puzzle 类型及缺少固定实体 ID 的脚本实例不会经过同一条连接提取链。
- 模板默认值、变体、实例覆盖、运行时值尚未在一个统一结构中保留并合并。读取一个层次缺字段，不能推断机关没有关联对象。
- 运行时状态解释采用组件类型规则；同样的 0 可以表示门关闭、电梯第一层或平台起点，不能用一个布尔开关替代。

## 研究时制定的实现顺序

1. 通用属性和引用采集：保留实例、组件、模板与覆盖来源；统一读取位置、实体引用、脚本槽位、路径、挂点和条件。不按模板名猜坐标，也不先按机关类别丢弃字段。
2. 建立关系图：区分“控制”“配对”“移动”“依赖”和“事件触发”。解析实际类型及动作语义后再生成导航边；开关到门的连线不是玩家行走线。
3. 引入少量行为处理器：开门、展开桥面、沿轨迹移动、升降、弹射、绳索、传送。相同组件或能力的新模板自动复用，未知类型输出缺少哪项数据。
4. 运行时补充：用实体映射、实际模型、动态导航连接和状态刷新静态图，持续保持只读。广域配置解析与图构建在资源／导航工作线程，主线程只做有界取样。
5. 特殊动作处理：限时桥需加入剩余时间和通过时间；连续弹射需组合多段运动；画卷或复杂关卡脚本需解释触发链。这些新增的是行为规则，不应变成每个点的手写例外。

普通门沿用当前规则：原始控制关系明确且开关实际可达即可规划开门后的路线，不需要离线服成功执行开门作为前置条件。实际通过仍使用门的状态和碰撞约束。

## 证据位置

- build/mechanism-generic-research/api.json、nav-and-actions.json：客户端元数据声明。
- build/mechanism-generic-research/old-dam-properties.json、inspect_properties.py：通用组件属性提取结果和只读脚本。
- build/mechanism-generic-research/*postmodel.json：本轮原生工具导出的四个预制体。
- build/mechanism-generic-research/summary.json：记录数量、未解析项与文件内导航面检查。

REA 验证的离线客户端 GameAssembly.dll SHA-256：92a1dc8de00d43a18b62f4042f5d87df8a069d71ea9a71762c97677451a9e616。元数据解码由项目现有只读解析器完成，不将其输出标成 REA 反编译证据。元数据声明不能证明运行时返回值，保存的配置不能证明本次玩家的任务状态。

# 立体结构图的连续落脚点识别

地图面板收到有效角色 XYZ 后，按采样时间调用 `Detector::observe`。检测器只保留最近一小段坐标、当前动作和本场景最多 32 次已通过的箱体翻越。关掉面板、失焦、采样中断超过 300 毫秒或位置突变会取消未完成的动作。切换场景或地图代次会清空复访提示。数据不写入存档。

## 识别结果

- 第一次接近时，若两次跳跃均符合估算，黄圈标出蘑菇顶面，虚线指向箱顶内侧的青色落点。文字提示哪一跳可能需要冲刺。仅找到附近箱顶时，单独显示箱顶待验证。
- 角色连续两次上跳，每次停稳至少 240 毫秒，识别器依次记录中间落脚点和上层。未匹配静态碰撞的落脚点只说明轨迹有停留，无法判定实体种类。
- 下落后沿前进方向越过上层，才记录一次单向翻越。匹配箱顶时还要求从箱体包围盒的一侧到另一侧。图上线段连接观测点，不能用于连续碰撞或危险区判定。
- 起点和终点均有地面支撑且确认经过箱顶时，本场景下次从起点一侧接近会显示黄色历史路径。未推断逆向通行，也不会直接加入全图可通行边。

## 碰撞窗口

运行时优先读取 `traversal/<资源版本>/<scene>.bin`，保留匹配的旧 `traversal.bin`。缺少对应缓存时，原生资源工作进程自动导出该地图的已知静态碰撞与空气墙，后台构建索引。辅助支撑面仍由实际导出内容决定，不能把所有物体自动当成可站立平台。角色每 200 毫秒查询附近支撑；实际任务阶段和开关状态仍可能未知。详见 [跨地图说明](../../docs/NAVIGATION_CROSS_MAP.md)。

`pack_window.py` 仅在制作数据时需要 NumPy。输入为同名前缀的 JSON 和 NPZ。JSON 包含 origin、radius、halfHeight、triangles 和 shapes，每个形状含 name 和 bounds。NPZ 的 triangles 是世界坐标下的 N×3×3 数组。支撑部分只保留可能支撑角色的面和箱体范围，不打包角色轨迹；不能把它当作实体障碍数据。

可选 `--obstacles <solid-prefix>` 加入独立的真实固体碰撞网格，保留竖直墙面。也可用 `python pack_obstacles.py <旧traversal.bin> <solid-prefix> <新traversal.bin>` 保留原有蘑菇、空气墙和支撑数据。solid JSON 必须含相同的 scene/version、origin、radius、halfHeight、triangles，NPZ 为世界坐标三角形。导出器负责排除触发器、任务阶段变体和未确认的碰撞选项。半径描述导出范围，不意味着范围内没有遗漏碰撞或实时危险。

`python prepare_solids.py <decoded-physics-prefix> <scene-id> <resource-version> <solid-prefix>` 筛选基础分区、已知非触发布局和碰撞选项。除零选项外，资源版本 29286495 的静态盒子可保留已核实的 Unwalkable、Unclimbable、IgnoreCamera 等组合；它们不表示忽略角色碰撞。动态、可破坏、IgnoreCollider、未知选项、触发器和阶段变体仍不作为已确认静态实体。不接收目标、角色位置或路线参数。输入 NPZ 还需 ids（每面对应的形状编号）；形状 JSON 需 key、flags、layer，后者不能当作已验证的 Unity 碰撞层掩码。未知值排除后仍不能宣称周围为空。

旧导出在解码前已过滤这些盒子时，用 `restore_static_boxes.py <旧solid-prefix> <excluded-shapes.json> <新solid-prefix>` 按原始定向变换恢复，然后 `pack_obstacles.py` 重新打包。复现、版本证据及护栏回归见 [NAVIGATION_RAILINGS.md](../../docs/NAVIGATION_RAILINGS.md)。

EFWALK04 在 v3 空气墙段后追加独立障碍窗口和三角形。最多接收 600 万面，校验有限坐标、场景版本和完整文件长度，兼容 v1–v3。后台加载时构建不可变 BVH，并与寻路线程共享；不在 Unity 采样或渲染线程解析、建索引。普通跳跃和下落的实体检查使用这个网格，已知命中直接排除，未命中仍不等于已验证无即死区。

```text
python prepare_caps.py <decoded-streams> <StringPathHash.bin> <unpacked-mesh-dir> <dynamic-catalog.json> <caps.json> --scene <scene-id>
python pack_window.py <collision-prefix> <scene-id> <resource-version> <output-dir>/traversal.bin --caps <caps.json> --walls <walls.json>
```

`prepare_caps.py` 用 NumPy 和 UnityPy 读取已经解压的动态场景分块和对应的 Unity 网格。当前支持 Amanita 单体碰撞记录，按实例旋转和缩放还原菌盖。最高顶点和半径 0.35 米圆周八处都要有支撑，最大落差不得超过 0.18 米。空气墙 JSON 含 scene、version 和 walls。每条墙含 id、points（XZ 折线）、span（世界高度上下限）、default 和 check。旧格式缺少空气墙时不视为已排除障碍。

## 两段跳跃

移动参数来自资源版本 29286495 的 MovementSetting_Default。普通跑和冲刺的地面速度分别为 5 和 7 米/秒，加速度为 40 和 60 米/秒²。以 2.1 米为最大跳高，上升重力取 40，顶点停留 0.1 秒，下降重力取 38。由目标高差求下降到落点时的时长。假定保持前进输入，起跳水平速度分别从 6 和 9 以每秒 5 米/秒降至 4.75 和 6.5。积分得到水平距离估计。跑跳不足才选冲刺。第一跳检查起点后方的助跑支撑，第二跳从菌盖顶部估算。

两段均检查有限长空气墙与角色扫过的高度范围。默认开启且没有条件的墙阻止推荐，条件墙或默认关闭的墙在相交时显示待核实。当前没有完整的实体启用状态、连续实体扫掠和即死区证明。候选仅用于标注，不自动批准为安全通路。

## 验证

运行 CTest 的 `native_traversal`。原生 GPU 测试程序支持 `--traversal`，接收标题为 `frame,x,y,z` 的 CSV。frame 为 60 帧录像中的帧号，允许非等间隔采样，每次渲染只发布一条记录。测试按录像时间计算停留时长，末尾重复帧不计入停留。截图取渲染中点，JSON 记录最终状态。

```text
map_gpu_host.exe dx11 <game-root> result.rgba <frames> 1.6 1 <scene-id> --traversal <recording.csv>
```

回放只能证明该样本经过了实际地图面板的识别与绘制流程。输入坐标的精度、采样频率和停留时间会影响结果，快速连续起跳可能漏检。

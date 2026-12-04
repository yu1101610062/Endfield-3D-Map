# 客户端当前追踪目标读取

2026-12-04，在独立离线客户端中直接调用游戏自带的 IL2CPP getter，已取得预设设施与自建标点的当前追踪对象。两次均由用户追踪后关闭大地图，再执行读取。目标读取不依赖截图、服务端日志或追踪键中的坐标片段。

后续已接入地图 Mod 的原生采样结构和导航终点。与产品共用 `il2cpp_reader.cpp` 的诊断 DLL 在当前离线客户端成功读到角色和自建追踪点。DX11 与 Vulkan 原生绘制宿主已验证导航显示。正式服进程内的新版实测仍未进行。

## 读取链路

程序集为 `Gameplay.Beyond.dll`，命名空间为 `Beyond.Gameplay`。

```text
GameInstance.get_player()          // 静态 getter
  → mapManager                    // GamePlayer 的对象字段
  → get_trackingMarkInstId()       // 当前追踪键，System.String
  → GetMarkInstRuntimeData(key, out data)
```

最后一个方法的签名为 `System.Boolean GetMarkInstRuntimeData(System.String, Beyond.Gameplay.MarkInstRuntimeData&)`。通过名称和完整签名解析，不保存本次运行的地址或字段偏移。传入 getter 返回的托管字符串即可。

`data` 的共享字段包含 `instId`、`mapId`、`levelId`、`templateId`、`position`、`tierId`、`tierIndex` 和 `m_isTracking`。本次返回的具体类型分别为 `StaticMarkInstRuntimeData` 和 `CustomMarkInstRuntimeData`。

## 关图后实测

| 目标 | 客户端返回的 XYZ | 楼层 ID | 楼层索引 |
| --- | --- | --- | --- |
| 协议采录桩，serverIndex 4658 | (-1809.2584228515625, 327.6470031738281, -1913.093994140625) | 521 | 3 |
| 自建标点，标记1 | (-1730.411376953125, 0, -1953.0556640625) | 519 | 5 |

两者的 `levelId` 均为 `map02_lv011`，`m_isTracking` 均为 `true`。自建标点的 `isSelect` 为 `false`，说明关闭地图并结束选中不影响追踪读取。

采录桩追踪键为 `mark_dg_blackbox42200071085`。自建点追踪键为 `cus_mark_mark_cus_1_map02_lv011_-1730_-1953`。精确小数来自运行时对象的 `position` 字段，不从字符串截断值还原。

此前空追踪对照样本返回空字符串与空追踪信息对象。尚未通过这份最终诊断脚本专门重测取消操作、跨场景切换或每类收集物。

## 导航接入约束

- 使用 `data.position` 作为原始目标位置。本次 `get_trackingMarkPointInfo()` 返回的 HUD 对象具有 `(0,1,0)` 显示偏移，`trackRealPos` 和 `showPos` 的 Y 比原始位置高 1，不能直接当作落脚点。
- 自建标点本次返回 Y 为 0。保留精确 XZ 和楼层信息，通过地形求解实际高度。若对应多个可行表面，保留歧义，不能直接选角色所在层。预设设施的坐标也仍需投影到可站立表面后用于导航。
- `showPoint=false` 表示 HUD 显示状态，本次自建标点仍然处于追踪中。不能据此清除路线，也不能依据 `isSelect` 判定取消。
- 区分未追踪、目标数据暂未就绪和接口不可用。仅在成功取得空追踪键时报告未追踪。读取异常不得冒充取消，旧目标不得继续冒充当前目标。
- 在 Unity 主线程执行 getters，复制数据到本地快照后再交给导航线程。跨调用持有托管对象时使用 GC handle，释放每次采样的临时引用。切换中若 `instId` 与当前键不一致，或 `m_isTracking=false`，等待下一次采样。

诊断脚本在既有离线调试客户端内运行，通过主线程队列读取元数据、getters 和字段。没有调用追踪切换或游戏世界状态 setter。地图 Mod 现有 `native/il2cpp_reader.cpp` 已提供元数据查找、字段读取、`runtime_invoke` 和 GC handle 基础设施，可沿用其方式接入上述链路。

## 正式客户端适用范围

本机离线调试副本与正式安装目录的两个关键文件 SHA-256 完全一致。

```text
GameAssembly.dll
92a1dc8de00d43a18b62f4042f5d87df8a069d71ea9a71762c97677451a9e616

global-metadata.dat
37c838f5ec9f5bee914b2b88b0ea7684a1b61b87b1cf13d5fd5d86b9778d794f
```

这确认本机当前版本具有相同的代码和元数据，可作为现有 Mod 接入的具体依据。游戏版本更新后需要重新核对签名和行为。

2026-12-04 已在正式服旧水坝通过 Mod 原生采样器实测：读取到塔晶追踪键 `mark_detector_star42200031161`，精确位置 `(-1752.649169921875, 307.25, -1914.6787109375)`，楼层 512；角色位置为 `(-1717.920654296875, 230.5180206298828, -1978.6146240234375)`。数据来自运行模块的 getter 快照，未使用截图还原坐标，未修改游戏状态。这只验证该次正式服目标读取，不代表所有类型或完整路线均已通过。

运行模块每秒在 `%LOCALAPPDATA%/Endfield3DMap/navigation-<pid>.json` 原子更新本地诊断快照，包含已读到的角色、追踪目标与导航结果。文件写入在维护线程执行，不增加游戏 getter 调用。诊断 `pid`、心跳、`sample_ms` 和构建时间用于区分旧文件。未连通、阻挡、候选后半程分别保留原因，不把缺失路线误报为追踪失败。

## 本机复核材料

以下材料位于被 Git 忽略的本机研究目录，未随源码提交。仓库副本可能不包含这些文件。

- [最终一次性读取脚本](../build/route-study-20261204/client-tracking/read-client-target.js)，通过同目录 `bridge.js` 执行
- [最终自建标点快照](../build/route-study-20261204/client-tracking/response-client-final01.json)
- [预设设施原始对象](../build/route-study-20261204/client-tracking/response-runtime05.json)
- [自建标点原始对象](../build/route-study-20261204/client-tracking/response-runtime06.json)
- [空追踪对照](../build/route-study-20261204/client-tracking/response-snapshot03b.json)
- [文件版本对照](../build/route-study-20261204/client-tracking/version-proof.json)

离线调试客户端的临时脚本配置在验证后恢复原文件，供后续正常启动使用。当前已运行的进程保留诊断队列，退出后结束，不持续自动采样。

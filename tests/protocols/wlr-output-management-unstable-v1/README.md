# `wlr-output-management-unstable-v1` 测试规范

## 范围

- XML / interface：`dde-wlroots/protocol/wlr-output-management-unstable-v1.xml` /
  `zwlr_output_manager_v1`、head、mode、configuration 与 configuration-head v4。
- 测试源码：`tests/protocols/wlr-output-management-unstable-v1/`。
- Fixture：完整 Treeland desktop integration fixture，起始有一个 `1920×1080` headless output，
  回滚用例分别扩展到 2、3 或 4 个原生输出。
- 覆盖等级：**P / E**；P 覆盖 native global 的快照、transaction 与生命周期，E 覆盖配置经
  `WOutputManagerV1` 和会话输出通道提交到真实 output 的 position、transform 与 scale。

## 必须观察到的结果

| XML 语义 | 客户端动作 | 必须观察到的结果 | 证据层级 |
| --- | --- | --- | --- |
| 初始 output 描述 | bind manager v4 并 roundtrip | 一个 head、`name`、`description`、virtual mode 的 `size`、`current_mode`、`enabled`、`position`、`transform`、`scale`、`adaptive_sync` 与携带 serial 的 `done`；仅在固定刷新率时要求 `refresh` | P |
| enabled configuration test | 用最新 serial 创建 configuration，为唯一 head 调用 `enable_head`、custom mode、position、transform、scale、adaptive-sync 后 `test` | 唯一 `succeeded`，无 `failed/cancelled`；不改变 output 状态 | P |
| disabled configuration test | 新 configuration 对唯一 head 调用 `disable_head` 后 `test` | 唯一 `succeeded`，不关闭 fixture output | P |
| apply 的业务结果 | enabled configuration 设置 custom `1920×1080`、position `(37,53)`、`transform=90°`、`scale=2` 后 `apply` | `succeeded`，fixture 从真实 production output 读取到 enabled、坐标 `(37,53)`、90° 与 scale 2 | E |
| 恢复配置 | 用新 serial apply `(0,0)`、normal transform、scale 1 | `succeeded`，真实 output 回到 `(0,0)`、normal、scale 1 | E |
| 跨屏配置失败后恢复 | 完整配置 `test` 成功；`apply` 时最后一个原生 output 拒绝一次提交；随后重试同一布局 | 确认其他输出实际提交过新模式；失败应答恰好一次，已提交输出回到原配置；重试后逐头读回新位置、模式、刷新率、缩放和旋转 | E |
| 恢复提交再次失败 | 第二屏拒绝配置，第一屏再拒绝恢复提交 | 读取到第一屏实际保留的新模式与旋转、旧布局位置；无遗留提交，合法重试成功 | E |
| 切换单屏时失败 | 先只启用首屏；切换目标单屏时点亮最后一屏且改变模式，再让第一屏拒绝关闭 | 第一屏拒绝关闭时，目标屏已点亮但尚未加入桌面布局；恢复目标屏的模式、刷新率、缩放与旋转并将其停用，其他停用头保持原状态，能恢复扩展 | E |
| 会话交接 | 暂停提交帧并申请新配置；切换到另一会话，再切回原会话 | 原请求失败一次，暂存的尺寸与旋转不进入原生状态，能重新申请 | E |
| 提交重叠与输出移除 | 暂停提交帧；申请多屏配置后再申请一次；移除尚待提交的最后一屏 | 第二个请求不覆盖第一个；恢复帧前两个请求都已各失败一次；拔出头只收到一次 `finished`，首屏的模式、位置、缩放与旋转保持原值 | E |
| 过期 serial | 拔出后用拔出前的 serial 提交剩余输出配置 | 恰好一次 `cancelled`；未进入生产 apply，剩余输出不被关闭 | P / E |
| manager/head/mode 生命周期 | `stop`、收到 `finished`，release head 与 virtual mode | `finished` 恰好一次，client 可释放子资源 | P |

## 生产结果

wlroots 原生实现 `wlr_output_manager_v1`；waylib 的 `WOutputManagerV1` 由会话创建。
`requestTestOrApply` 经会话的输出通道交给 `OutputManager::testOrApplyConfiguration()`。

测试不会在 fixture 伪造 configuration result。`test` 对真实 output 调用
`wlr_output_test_state()`；`apply` 进入 production render/commit job，所有提交成功后才更新布局并应答。
故障注入在 native `precommit` 替换一次 backend 提交回调，保留原有预检、提交完成和应答路径。
在需要固定提交顺序时，fixture 暂停自动帧、驱动第一轮原生提交，再由客户端等协议应答。
fixture 从 `RootSurfaceContainer` 读取真实的布局成员及位置，并读取原生输出的模式、刷新率、旋转和缩放。

### E 级覆盖流程

1. fixture 在 CI 的 `WLR_BACKENDS=headless;WLR_RENDERER=pixman` 环境创建一个真实
   `1920×1080` headless `wlr_output`，不依赖物理显示器、GPU 或系统 display manager；
2. client 以 manager `done` 的最新 serial 创建完整 configuration，提交 custom mode、position
   `(37,53)`、90° transform 和 scale 2；
3. production `WOutputManagerV1` 发出 apply signal，`OutputManager` 对真实 output 建立 commit job；成功
   回调更新 output layout 并发送 configuration `succeeded`；
4. client 在成功 event 后调用 fixture，fixture 从同一个 production `WOutputItem` 读取位置，并从
   同一个 `WOutput` 读取 orientation 和 scale，必须分别为 `(37,53)`、90°、2；
5. client 用新 serial apply normal、scale 1、`(0,0)`，并以相同的 production state readback
   验证恢复。

步骤 4 与 5 不读取 client event 缓存，也不调用测试专用 setter；因此该结论是 E 级。

## 已知边界 / 下一项结果

- headless output 没有固定 mode；测试以生产 headless 的 custom `1920×1080` mode 覆盖
  `set_custom_mode`。有固定 mode 的 GPU/X11 runner 可补 `mode/size/refresh/preferred/current_mode` event
  与 `set_mode` 的 I/E 路径。
- duplicate/unconfigured/used configuration 的 error 应由独立连接断言，避免破坏主 E 链路。
- adaptive-sync、物理热拔插、真实 DRM 多头约束和 VT 切换需要硬件 runner。输出状态回读不等同于像素回读。

# `treeland-wallpaper-shell-unstable-v1` 测试规范

## 范围

- 测试源码：`tests/protocols/treeland-wallpaper-shell-unstable-v1/`
- Fixture：协议 fixture。
- 覆盖等级：**I/P**。

## 实际请求与预期结果

| 场景 | 客户端发送 | 生产业务逻辑与断言 |
| --- | --- | --- |
| shell surface | 用 `wl_surface` 创建 wallpaper surface | production shell 跟踪资源创建与销毁，并按协议分配独立 wallpaper role / role object |
| 生命周期事件 | 驱动 failed/play/pause/slow-down 路径 | 客户端收到相应资源事件 |
| notifier | 订阅并驱动 add/remove | 收到 notifier 的 payload 与生命周期事件 |
| 重建 | 销毁 wallpaper role 后再销毁 `wl_surface`，重建 surface 与 wallpaper | 新连接可重新创建，`producedWallpapers()` 随创建/销毁变化 |
| 错误销毁顺序 | 持有 wallpaper role 对象时直接销毁 `wl_surface`（新连接） | 收到 `wl_surface` 协议错误 `WL_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT`（4），服务端不崩溃 |

## 已证明的生产链路

覆盖 wallpaper shell 与 notifier 的生产资源实现。

`get_treeland_wallpaper_surface` 对传入 `wl_surface` 调用
`wlr_surface_set_role()` 与 `wlr_surface_set_role_object()`，使协议对象真正拥有
wallpaper role 并受 wlroots 的 role object 生命周期约束；role 冲突或已有 role object
时不再登记到 `producedWallpapers`/表面列表。协议对象保存的表面资源经销毁监听器跟踪，
`wSurface()`、`surfaceResource()` 在表面销毁后返回空，`ready()` 遇到已销毁表面安全
返回，`WallpaperSurface::getContentGeometry()` 也返回空矩形。

`wallpaper_surface.ready()` 的完成条件属于已有的生产生命周期：surface 已 mapped 或已有
committed buffer 时，`ready()` 立即置位并发出 `ready`；否则它等待后续
`WSurface::commit`。该协议对象不会为无 shell role 的 client surface 主动调用 `map()`。

## 未覆盖

基础测试覆盖无 buffer 时由下一次 commit 完成 `ready` 的时序，但没有 output 上的 mapped
wallpaper surface 或渲染读回。无 role client 的空/带 buffer commit 不应被当作 map 的替代。
事件不代表壁纸已经可见或播放。与 manager 的资源关联由
[`wallpaper-desktop-v1`](../treeland-wallpaper-desktop-v1/README.md) 验证；实际 wallpaper owner 的映射、
QML 接入、最终 output 像素与媒体播放仍未覆盖。

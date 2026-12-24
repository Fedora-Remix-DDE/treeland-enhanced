# `wayland-cursor-shape-v1` 测试规范

## 范围

- XML / interface：`wp_cursor_shape_manager_v1` / `wp_cursor_shape_device_v1`（version 2）
- 测试源码：`tests/protocols/wayland-cursor-shape-v1/`
- Fixture：headless output fixture + setup 显式声明 seat 指针能力 + 映射的真实 `xdg_toplevel`
- 覆盖等级：E

## 必须观察到的结果

| 场景 | 客户端动作 | 必须观察到的结果 | 证据层级 |
| --- | --- | --- | --- |
| 声明能力 | setup 中 `WInputDevice::Type::Pointer` + `attachInputDevice` | 客户端 `capabilities` 事件含指针位 | P |
| 获得真实 enter serial | 映射 toplevel 后通过 `WaylandServer::setCursorPosition()` 移入窗口 | 客户端收到 `wl_pointer.enter` 且 serial 非 0 | E |
| 绑定全局 | 绑定 `wp_cursor_shape_manager_v1`（v2） | 资源创建成功 | P |
| 创建设备 | `get_pointer(wl_pointer)` | 返回非 NULL 的 `wp_cursor_shape_device_v1` | P |
| 非法 serial 忽略 | `set_shape(serial=0, POINTER)` | 生产 `WSeat::requestedCursorShape()` 不变 | **E** |
| 合法 serial 生效 | `set_shape(enter_serial, POINTER/TEXT)` | 生产 `WSeat::requestedCursorShape()` 分别变为 `Pointer`/`Text` | **E** |
| 合法后再非法 | `set_shape(serial=0, TEXT)` | 光标形状保持上一次合法值 | **E** |
| `set_cursor` serial 校验 | `wl_pointer.set_cursor(0, surface)` 与 `set_cursor(enter_serial, surface)` | 非法 serial 不改变 `WSeat::requestedCursorSurface()`，合法 serial 才接受 | **E** |
| 旧 enter serial 失效 | 光标离开再进入窗口得到新 enter serial 后，用旧 serial 调 `set_shape` | 旧 serial 被忽略，新 serial 生效 | **E** |

## 生产结果

测试映射真实 xdg_toplevel，通过生产 `WaylandServer::setCursorPosition()` 让客户端收到真实
`wl_pointer.enter` serial，再经生产 `WCursorShapeManagerV1`/`WSeat` 处理 `set_shape` 和
`set_cursor`，回读 `WSeat::requestedCursorShape()` 与 `requestedCursorSurface()`。

## 已知边界 / 下一项结果

未捕获实际光标像素（V 级）。未验证 `cursor_shape` table 完整枚举与错误 shape 值。

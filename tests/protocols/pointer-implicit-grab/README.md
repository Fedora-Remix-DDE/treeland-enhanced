# `pointer-implicit-grab` 测试规范

## 范围

- 协议：无新增 XML；验证核心 `wl_pointer` implicit grab 与 Treeland `WSeat` hover/focus 联动。
- 测试源码：`tests/protocols/pointer-implicit-grab/`
- Fixture：headless output + 测试指针设备 + 映射 `xdg_toplevel` + 顶层 compositor QML hover item
- 覆盖等级：E

## 必须观察到的结果

| 场景 | 客户端/合成器动作 | 必须观察到的结果 | 证据层级 |
| --- | --- | --- | --- |
| 获得指针焦点 | 将光标移入映射 toplevel | 客户端收到 `wl_pointer.enter`，serial 非 0 | E |
| 按键按下 | 合成器指针发出 `BTN_LEFT` press | 客户端收到 press，button 状态为按下 | E |
| 拖拽中 hover 目标变化 | 光标移到覆盖在窗口之上的 compositor QML hover item | Qt 向窗口 EventItem 发 `HoverLeave`，但生产 `WSeat` 不清 wl_pointer focus，客户端不收到 `leave` | **E** |
| 物理释放 | 发出 `BTN_LEFT` release | 客户端收到 release，随后才收到 `leave`，不会丢 release | **E** |
| 拖拽中离开再回到原表面 | 按下后移出窗口再移回，再释放 | 全程不产生 leave，release 正常送达 | **E** |

## 生产结果

测试通过真实 `WaylandServer::setCursorPosition()` 驱动指针 focus，通过合成器指针设备的
`wlr_pointer.button` 信号走生产 `WSeat::notifyButton()` 路径。顶层 QML hover item 触发真实
Qt Quick `HoverLeave`/`HoverEnter`，验证 `WSeat` 在按钮按下期间保持 implicit-grab 表面的
wl_pointer focus，并在释放后同步 focus 与按钮状态。

## 已知边界 / 下一项结果

未验证触摸 implicit grab 和多按键组合释放顺序。

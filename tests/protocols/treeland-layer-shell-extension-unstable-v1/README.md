# layer-shell-extension-unstable-v1

覆盖等级：P。

测试在真实 layer-shell surface 上创建 extension object，并以无效 pointer serial 发起
`begin_resize`，断言收到 `resize_rejected(bad_serial)`。

第二个用例验证协议对象的生命周期约束：创建第二个 layer surface 及其 extension object，
随后先销毁 layer surface、再销毁 `wl_surface`。服务端必须自动销毁 extension 协议对象
（fixture 回读对象指针已清空），不能继续保留已销毁 surface 的裸引用。成功 resize、
尺寸 clamp 和 `resizing` 生命周期需要可控的真实 pointer button serial，当前未覆盖。

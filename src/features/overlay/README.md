# features::overlay

当目标游戏窗口超过物理展示屏尺寸时，Overlay 通过 WGC 捕获游戏画面并经 D3D11 等比缩放呈现，同时接管鼠标交互。

## 架构划分

- **`host/`（共享视频显示内核）**：负责 `overlay_hwnd` 控制面、WGC 捕获与 D3D11 渲染，不关心具体鼠标交互方式。
- **`modes/`（物理隔离的双模式）**：`MoveWindow`（单屏透明目标窗 + 移窗）与 `VirtualDisplay`（虚拟屏承载 + 光标路由 + 自绘光标）彼此零依赖，仅在生命周期、渲染叠加与事件入口处按 `OverlayMode` 分派，不引入 OOP 继承层次。

## 状态生命周期

`OverlayState` 按生命周期分为三层，修改状态字段时应按归属放入对应层：

- **`HostState`**：跨会话复用的 `overlay_hwnd`、D3D11 与 WGC 捕获资源，停机后延迟 3 秒回收。
- **`SessionState`**：单次运行的会话态，停机时统一重置，避免残留脏状态。
- **`VirtualDisplayEnv`**：虚拟屏分辨率快照，生命周期略长于单次 `SessionState`——窗口从超分辨率缩回展示屏内时，必须先停叠加层、迁回游戏窗口，再恢复虚拟屏分辨率。

## 线程所有权与不变量

1. **主 / UI 线程（`overlay_hwnd`）**：独占叠加层生命周期、窗口尺寸/布局、WGC 帧池重建与 3 秒延迟清理。
2. **WGC 回调线程**：只负责取帧并持 `render_mutex` 推渲染；检测到尺寸变化时仅 `PostMessage` 交回主线程，不直接改窗口或重建帧池。
3. **单一 `worker` 线程**：独占 `WINEVENT_OUTOFCONTEXT` 钩子、定时轮询、被动 `WM_INPUT` 与交互状态机。
   - `win_event_proc` 只做 `PostMessage` 转发，绝不在回调内直接修改状态，防止重入。
   - 对外部窗口（如任务栏 `Shell_TrayWnd`）发消息必须使用带超时的 `SendMessageTimeoutW`，防止阻塞 `worker` 线程。
4. **停机顺序**：必须先停止捕获并等待 `worker` 线程完全退出，再还原光标、目标窗口样式/位置与虚拟屏模式。
5. **`VirtualDisplay` 渲染与光标**：先画入离屏 `scene_texture` 缓存干净底图，再拷贝至后缓冲叠画自绘光标，以支持 120Hz 独立光标重绘与 XOR/反色光标底图采样；叠加层运行时由其独占 `ClipCursor`。

## 外部依赖边界

- 外部模块只应依赖顶层 `overlay.hpp`、`state.hpp`、`geometry.hpp`，不得直接包含 `host/`、`modes/` 或 `worker.hpp`。
- 窗口变换协同与黑边热切换均通过 `overlay.hpp` 对外接口完成，不得在外部直接改写内部运行态或用硬重启替代原地刷新。

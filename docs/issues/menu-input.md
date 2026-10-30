# 首次设置吞掉输入，但窗口没被画出来

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 用户实机反馈：**进游戏之后鼠标没了，不能点选项，也转不了视角**。
> 这一条**不是 GPUParticles 的锅**，是 Community Shaders 上游的一个条件不一致，
> 但它会把整个游戏变成「没有鼠标」，所以必须在本 fork 里修掉。
>
> 相关：[`performance.md` §20](./performance.md)（同一轮 review 的另外三条）

---

## 1. 现象

| 项 | 内容 |
|---|---|
| 现象 | 进游戏后鼠标光标消失，游戏收不到鼠标与键盘事件 |
| 表现 | 点不动游戏菜单的任何选项，视角转不动 |
| 触发条件 | CS 的**首次设置**（欢迎界面）尚未完成，且没有其它东西要求画 overlay |
| 是否与 GPUParticles 有关 | **否**（上游 CS 1.9.0 就有，见 §4） |

---

## 2. 机制

两个条件的口径不一致：

**吞输入**（`CommunityShaders/src/Menu.cpp`）：

```cpp
bool Menu::ShouldSwallowInput()
{
	auto editorWindow = EditorWindow::GetSingleton();
	return IsEnabled || HomePageRenderer::ShouldShowFirstTimeSetup() || (editorWindow && editorWindow->open);
}
```

`ShouldShowFirstTimeSetup()` 在其中 ⇒ **首次设置待完成时，游戏收不到任何鼠标 / 键盘事件**。

**画窗口**（`CommunityShaders/src/Menu/OverlayRenderer.cpp`）：

```cpp
bool OverlayRenderer::ShouldSkipRendering()
{
	...
	return !(shaderCache->IsCompiling() ||
			 Menu::GetSingleton()->IsEnabled ||
			 EditorWindow::GetSingleton()->open ||
			 abTestingManager->IsEnabled() ||
			 (failed && !hide) ||
			 effectFailed ||
			 globals::features::performanceOverlay.settings.ShowInOverlay ||
			 renderDoc->IsAvailable());
}
```

**没有** `ShouldShowFirstTimeSetup()` ⇒ 首次设置待完成、而其它条件都不成立时，
整个 overlay 被跳过 ⇒ `RenderFirstTimeSetupOverlay()` 根本没跑
⇒ **那个会设置 `io.MouseDrawCursor = true` 的对话框没有被画出来**。

于是形成一个闭环：

```
首次设置待完成
   ├─ ShouldSwallowInput()  = true  → 游戏收不到鼠标 / 键盘
   └─ ShouldSkipRendering()  = true  → 对话框没被画，ImGui 光标也没画
        ⇒ 玩家看到的是「鼠标没了，游戏点不动」，屏幕上却没有任何东西说明为什么
```

**「没有任何东西说明为什么」正是最难查的那种故障**：它不像崩溃那样有日志，
也不像画面错误那样有形状 —— 只有一个「什么都不能点」的黑洞。

---

## 3. 处置

`ShouldSkipRendering()` 的条件里补上首次设置：

```cpp
			 HomePageRenderer::ShouldShowFirstTimeSetup() ||
```

注释写明为什么：**吞输入的条件必须与画窗口的条件一一对应**。
凡是 `ShouldSwallowInput()` 认了的，`ShouldSkipRendering()` 就必须认 ——
否则就是「输入被吃了，但让玩家看见的那扇窗没画」。

修复后：首次设置待完成 ⇒ overlay 一定被渲染 ⇒
`HomePageRenderer::RenderFirstTimeSetupDialog()` 把 `io.WantCaptureMouse` /
`io.WantCaptureKeyboard` / `io.MouseDrawCursor` 都设上 ⇒
玩家看到欢迎界面、看得见光标、点得到按钮。

---

## 4. 这是上游的 bug，不是本 fork 引入的

对照 `extern/CommunityShaders`（上游 CS 1.9.0）：

| 文件 | 上游 1.9.0 | 本 fork（修前） |
|---|---|---|
| `src/Menu.cpp` `ShouldSwallowInput()` | 含 `ShouldShowFirstTimeSetup()` | 相同 |
| `src/Menu/OverlayRenderer.cpp` `ShouldSkipRendering()` | **不含** | 相同 |

两边一模一样 ⇒ **上游 bug**。本 fork 只是因为装了新的 CS 数据包
（首次设置的完成状态被重置）而撞上了它。

> 往上游提 issue 是可选动作；本 fork 先自己修好，因为「游戏没有鼠标」是不能带进
> 下一个版本的状态。

---

## 5. 验收（交给用户）

| 检查 | 期望 |
|---|---|
| 清掉 CS 的首次设置完成标记后启动 | **看到 CS 欢迎界面**，有 ImGui 光标，能点按钮 |
| 欢迎界面在屏幕上时点游戏画面 | 点不动（正确 —— 输入被吞给 ImGui 了） |
| 关掉欢迎界面后 | 鼠标与键盘**立刻**还给游戏，能转视角 |

> **如果用户看到的是「没有欢迎界面、鼠标也没有」**：先确认 CS 的
> `FirstTimeSetupCompleted` 标记 —— 设置菜单里的首次设置标记是**每会话**的，
> `isFirstTimeSetupShown` 会在会话内被置位。修好之后这个状态不再会出现，
> 但旧版本留下的设置文件可能仍然带着「已完成」或「未完成」，两种都能自洽。

---

## 6. 相关链接

* [`performance.md` §20](./performance.md)（同一轮 review 的三条性能修复）
* [`texture-array.md`](./texture-array.md)（2026-10-23 的闪退与贴图修复）
* 上游对照：`extern/CommunityShaders/src/Menu.cpp`、
  `extern/CommunityShaders/src/Menu/OverlayRenderer.cpp`

# 节点附着测试（Node Attachment）

> 📚 [文档中心](../README.md) > issues/ > 本文
>
> 相关：[`camera-space-saga.md`](./camera-space-saga.md)（§30–§39：矩阵 / 相机链已逐位验证；
> **§40：真正的根因是视口变换，已修复**）、[`debug-probes.md`](./debug-probes.md)（探针清单）。
> 实现在 `src/Features/GPUParticles.{h,cpp}` 的 Node Attachment 一节。
>
> **结论（2026-10-18）**：本测试用来把"相机空间 vs 投影"的争论变成目视判定，最终定位到的
> 是**粒子 pass 自己设的 viewport**（NDC→像素），见 saga §40。节点附着功能保留。

## 0. 为什么要有这个测试

§30–§39 的结论全部建立在「读日志 / 读矩阵」上：日志里的矩阵、shader 实际使用的变换、
画面上的像素这三者之间，一直靠间接推断连接。节点附着把这个争论换成一句可以目视判定的话：

> **把粒子挂到一个引擎节点上，云是否钉在那个节点上？**

- **钉住**：发射侧、坐标空间、投影三者自洽。因为节点用的是引擎自己的 `world` 变换，
  我们的投影若与引擎不一致，云不可能钉在引擎几何上。
- **不钉住**：只转动相机（人不移动）云仍相对物体滑动 ⇒ 问题在投影/相机链，不在发射。

这与引擎自身粒子系统的关系是一致的：B 类粒子系统就是挂在节点下的子节点，继承该节点的
`world` 变换。我们把它显式化，正是为了能在同一帧里把「发射源」和「投影」分开观察。

## 1. 前置

- Community Shaders 设置 → **GPU Particles** → `Enabled` 打开。
- 面板下方 **Node Attachment (test)** 一节。
- 建议先把 `Follow Player` 的 `Offset Z` 归零：默认值 64 会让云悬在玩家头顶，
  与「脚下的地形」对照时容易被误读（见 §30.7）。

## 2. 三个用例（按顺序做，每个只看一件事）

### 用例 A：静态世界几何（判定投影）

1. 控制台点选（或 `prid`）一个**静止**物体：石墙、石柱、桌子。关掉控制台（选择会保留）。
2. `Node source = Console selected` → **Scan nodes** → 在列表里选一个 `NiNode` / `BSFadeNode`
   （优先选有名字的；`<unnamed>` 也可以，看行尾的 world 坐标是否落在物体上）。
3. `Emitter` 选 0 号源；**取消勾选**上方 `Follow Player`。
4. 点 **Attach selected emitter to selected node**。
5. **只转动相机**（第三人称绕点、TFC 转视角），人不要移动。绕物体走一圈。

判读：

| 观察 | 结论 |
|---|---|
| 云钉在物体上（只随透视自然变化） | 投影链正确，问题不在矩阵/相机 |
| 云相对物体持续滑动、或绕相机转 | 投影问题被证实；记录下表并截图 |

### 用例 B：玩家骨骼（判定「是否跟随节点变换」）

1. `Node source = Player (3D)` → **Scan player**。
2. 选一个骨骼节点（名称含 `Bone` / `L` / `R` 之类，或看 world 坐标在角色身上）。
3. 可选：勾选 `Rotate direction with node`。
4. Attach，然后跑动、挥剑、潜行。

判读：粒子源随骨骼移动（含动画）⇒ 节点读取、`world` 变换、每帧时序都正确。
若源不动、或跳到世界原点 ⇒ 看面板 `delta` 是否为 0、行尾是否为 `unresolved`。

### 用例 C：相机（对照组）

1. `Node source = Camera (world root)` → **Scan nodes** → 选根节点。
2. Attach。

判读：云必须**随相机**（屏幕位置基本固定）。若此时云反而「钉在世界里」，
说明 attach 分支没有生效（对照 `delta` 与行尾 `| node:` 标记）。

## 3. 面板读数怎么读

| 读数 | 含义 | 期望 |
|---|---|---|
| `Origin` | `ResolveWorldOrigin()` 的返回值，即本帧 draw 真正使用的发射原点 | 附着后等于节点位置 |
| `Node world` | 附着节点的 `world.translate` | 每帧刷新 |
| `delta` | 两者之差 | **0.0000**；非 0 说明别的分支在覆盖 |
| 行尾 `\| node:` | `-` 未附着；绿色为已附着；橙色 `unresolved` | 与上方一致 |

## 4. 日志行（`Documents\My Games\Skyrim Special Edition\SKSE\CommunityShaders.log`）

节点名与坐标都会写进日志，所以附着状态不需要面板在场也能查：

| 行 | 何时打印 | 关键字段 |
|---|---|---|
| `[GPU Particles] Attachment resolved: emitter='…' source=console node='…' <NiNode> world=(x, y, z) path=N rotate=0` | 解析成功：启动、`Reload Emitters`、设置重载、点 Attach 之后 | **节点名 + world 坐标 + 子路径长度** |
| `[GPU Particles] Attach: emitter[<i>]='…' name='…' source=console node='…' <NiNode> world=(x, y, z) path=N rotate=0 resolved=yes` | 点 Attach 时 | 点击时的坐标，`resolved=no` 表示解析失败；`emitter[<i>]` 是按下时选中的下标 |
| `[GPU Particles] Attachment table (<reason>): N spec(s), M emitter(s)` + `spec[i] emitter='…'` / `emitter[i] file='…' attached=yes/no` | 附着表每次变化 | **谁被附着、谁没有**——判定「另一个 emitter 也跟着走」看这里 |
| `[GPU Particles] DIAGA emitter=0 file='…' source=console node='…' <NiNode> world=(x, y, z) origin=(x, y, z) delta=0.0000 rotate=0` | 每 30 帧，与 `DIAGE` 成对 | **`delta` 是判定量**（必须 0） |
| `[GPU Particles] Detach: emitter[<i>]='…' previous node='…' (1 spec(s) removed)` | 点 Detach 时 | 解绑前的节点名 |
| `[GPU Particles] Attachment for '…' did not resolve (console / N child step(s))` | 解析失败 | 源没有 3D，或路径失效 |
| `[GPU Particles] Attachment for '…' has no matching emitter (the file was renamed or removed)` | spec 找不到对应 emitter | 设置文件里有孤儿条目 |

## 5. 语义边界（避免误判）

- attach **只改发射原点**；已经存在的粒子保持绝对世界坐标（引擎的 world-space 粒子模式
  `BSParticleShaderProperty::useWorldSpace`）。判断「是否跟着走」请看**新喷出**的粒子，
  不要看旧云逐渐消散的过程。
- 优先级：**attach > Override Emission Source > FollowPlayer / INI**。附着时 `FollowOffset`
  与注入三件套都被忽略。
- 持久化的是 `source + 子节点索引路径 + 标签`，**不是指针**。换 ref、换 NIF、目标卸载后
  会显示 `unresolved`，重新 Scan + Attach 即可；`Reload Emitters`、容量变化、重启后
  会按记录重新解析。
- `Rotate direction with node` 只把节点的**旋转**作用到 `Direction` 与 `Gravity`，
  不乘节点缩放（缩放不是朝向的一部分）。

## 5.1 「另一个 emitter 也跟着走了」的三种成因（2026-10-20）

实机现象：GUI 里选中 **Box** emitter，Attach 之后 **Cone** emitter 的云也到了同一个节点。
代码复核（`src/Features/GPUParticles.cpp`）确认**附着链本身是逐 emitter 的**：
`ApplyAttachments()` 先把每个 emitter 的 `attachNode / attachLabel / attachRotateDirection /
attachAnchor` 清空，再用「spec 的 `emitterFile` == emitter 的 `fileName`」逐条匹配，
一条 spec 只会落到一个 emitter。因此「Cone 也移动」有三种可能的成因：

1. **`Follow Player` 是全局量（最可能）**。`Settings::FollowPlayer` / `FollowOffset*` 是
   **设置级**的，不是每 emitter：所有**未附着**的 emitter 都从同一个玩家位置 + 同一个偏移发射。
   节点若在玩家身上（或玩家就在节点旁边），Cone 的云本来就在那儿——它并没有被 attach，
   只是和 Box 的目标重合。**测试前必须取消勾选 `Follow Player` 并把 `Offset Z` 归零**
   （用例 A 第 3 步就是这么写的）。
   `Override Emission Source` 同样是全局覆盖，效果一样。
2. **设置文件里残留了 Cone 的旧 spec**。spec 随 settings 文件持久化；
   「只对选中的那个生效」的语义是「替换该 emitter 的那一条」，**别的 emitter 的旧条目不动**。
   面板现在有 **Clear all attachments** 按钮，可以一键清空整张表（否则只能手改 JSON）。
3. **两个 emitter 用了同一个键**。键是 INI 的文件名；现在加载时会检查重名并给出唯一化后缀
   （`box.ini#2`）与告警，所以这种情况会被日志点名，而不再是静默串扰。

### 判定方法

面板现在直接列出**整张附着表**（`Attached emitters: N of M` + 每行一个），
日志里每次附着表变化都会打印：

```text
[GPU Particles] Attachment table (apply): 1 spec(s), 2 emitter(s)
[GPU Particles]   spec[0] emitter='box.ini' source=console path=1 label='...'
[GPU Particles]   emitter[0] file='box.ini' name='fire_pillar' attached=yes label='...'
[GPU Particles]   emitter[1] file='cone.ini' name='fire_pillar' attached=no label=''
```

- 出现 `emitter='cone.ini'` 一行 ⇒ 成因 2（Cone 自己有 spec）。
- 只有 `emitter='box.ini'` 一行、`emitter[1] ... attached=no` ⇒ 成因 1（Cone 没有 spec，
  它的原点仍然等于玩家位置 / 节点位置）。
- `Attach:` 行现在带 `emitter[<index>]=` 与 `name=`，可直接核对按下时选中的是哪个。

## 5.2 本轮加固（2026-10-20）

| 改动 | 位置 | 目的 |
|---|---|---|
| `ApplyAttachments()` 改为「先全清 → 按 spec 逐条匹配」 | `GPUParticles.cpp` | 未选中的 emitter 不可能保留上一个节点的残留 |
| 重名检测 + 唯一化后缀（`file.ini#2`） | `LoadEmitters()` | 两个 emitter 不可能共享一个附着键 |
| `LogAttachmentTable()`：每次变化打印整张表 | `GPUParticles.cpp` | 一锤定音：谁被附着、谁没有 |
| 面板新增附着表清单 + **Clear all attachments** | `DrawSettings()` | 不用手改 JSON 就能清掉残留 spec |
| 面板读数从 `emitters.front()` 改为**当前选中的 emitter** | `DrawSettings()` | 多 emitter 下「World source」不再只反映 emitter 0 |
| `Follow Player` 的 tooltip 写明它是**全局量** | `DrawSettings()` | 这就是「另一个 emitter 也在那儿」的成因 1 |
| `deadCountBuffer` 按 **emitter 数**重建（新增 `bufferEmitterCount`） | `CreateParticleBuffer()` / `Draw()` | 新增 emitter 但总槽位没变时，freelist 头不会越界被钳到末元素（两个 emitter 共用 freelist） |

## 6. 记录模板

| 用例 | 相机动作 | 云是否钉住 | `delta` | 备注 / 截图 |
|---|---|---|---|---|
| A 静态物体 | 环绕 360° | 是 / 否 | 0.0000 | |
| B 玩家骨骼 | 跑动 + 挥剑 | 是 / 否 | 0.0000 | |
| C 相机 | 原地转视角 | 是 / 否 | 0.0000 | |

> 结论写回 [`camera-space-saga.md`](./camera-space-saga.md) 的新小节，不要只留在聊天记录里。

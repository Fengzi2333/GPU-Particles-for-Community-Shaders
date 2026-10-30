# 跨发射器全局 alpha 排序：停用 → 审计 → 恢复

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 2026-10-24：**恢复**「跨发射器共享排序列表」。
> 停用它的理由是「共享列表开着时仍然出现的那个视觉问题」，
> 本轮先把那一层审计清楚（排序算法本身、组结构、容量门禁），
> 再把共享列表打开。
>
> **实机验收（2026-10-24，1-7-3）**：用户明确确认“跨发射器排序相关的问题都解决了”。共享排序保持启用，本项闭合；不再以单发射器分组作为绕过方案。1-7-2 后置入口与容量误报回归已在 1-7-3 修正，过程见[后置绘制入口记录](./post-composite-particle-shading.md)。此验收不单独推定背景 AO/雾轮廓已通过，也不包含尚待排查的粒子暗边。
>
> 设计文档：[深度排序与 Alpha 混合](../design/depth-sorting.md)

---

## 1. 停用期间的现象（历史）

2026-10-24 上午，`BuildRenderGroups()` 里的合并查找被 `#if 0` 关掉，
每个 alpha / premultiplied 发射器**自成一组**：

| 项 | 内容 |
|---|---|
| 现象 | 两个 alpha 发射器的精灵**不再按深度交错**：一个发射器的整块盖住另一个，谁在上面由**发射器加载顺序**决定 |
| 不应出现 | ① 退回 additive 混合；② 粒子消失；③ 闪退；④ 帧率崩塌 |
| 与 GPUParticles 有关 | 是 —— 这是一处**有意停用** |

停用期间**排序算法、直方图、每桶计数器、组结构、混合模式一个都没动**，
动的只有「谁跟谁共享一张列表」。

---

## 2. 本轮审计查了什么

| 审计项 | 结论 |
|---|---|
| `groupEntryBase`（组内偏移） | 正确。`BuildRenderGroups()` 按组的累加顺序赋值，`EmitterData::groupParams.x` 带进 shader，build / histogram / scatter 三个 pass 都用它偏移访问 |
| 组内直方图与每桶计数器 | 正确。清零**每组一次**（`SortRenderGroup()` 入口），组内各发射器的 histogram 落在**同一份**直方图里，scan 产出一份组列表 |
| `groupTotalEntries` 与列表长度 | 正确。组列表长度 = 组内各发射器配额之和；每发射器的 build pass 恰好写 `quota` 个条目，散布 pass 恰好写满 `[0, totalEntries)` |
| 最大组合缓冲容量 | **有缺陷，见 §3** |
| dead 槽位 / sentinel | dead 槽位仍在列表里（顶点着色器把它缩成零尺寸四边形），不产生片元；这是设计，不是缺陷 |
| 深度方向 | 距离 = 粒子到相机的**径向距离**，bin = `(32767 - (asuint(distance) >> 16))`，**bin 越小 = 距离越远** ⇒ 列表从远到近 ⇒ back-to-front ✓ |
| 相机平移 | 相机位置取自 `PerFrameData::cameraPosAdjust`（影子状态的眼睛位置）；相机平移后同一批粒子的顺序**整体反转**，与径向排序一致 ✓ |
| 整数组被重用时机 | 组 A 排完 → 画完 → 组 B 才能覆盖同一份列表。D3D11 命令流保证「读 → 写」的顺序；组级 draw 在每次 draw 前**完整重绑** t0/t1/t2（`GPUParticles.cpp` 的组循环），所以顶点着色器不会读到上一组的列表 |
| 间接 / 直接 draw 映射 | 组级 draw 用 `DrawInstanced(4, group.totalEntries, 0, 0)`，实例号直接是组列表下标；顶点着色器变体 `GPUPARTICLES_SORTED_LIST` 读该列表，**不**再加 `slotBase`（列表里已经是池槽位号） |

### 2.1 审计工具

`CommunityShaders/build/ALL/gp-audit/sort_probe.cpp`：
在 **WARP** 上用**生产 HLSL**（`features\GPUParticles\Shaders\GPUParticles\Sort*.hlsl`，
`D3DCompile` 目标 `cs_5_0`，与 `tools\cs-check-shaders.bat` 同源）跑
**与 `SortRenderGroup()` 完全相同的 pass 序列**，读回排序列表做校验。

- 常量缓冲偏移取自**编译后 shader 的反射**：发射器块的成员顺序与 304 字节大小逐项核对，
  每帧块的 `GPUParticles_CameraPosAdjust` 直接读反射值。
- 三个场景：① 交错深度 + 不等配额 + 2 个 dead 槽位；
  ② 配额 257 / 300（**跨 256 线程组边界**）+ 第三组 100；
  ③ 中间一个**配额为 0**的发射器（组内偏移必须跳过它）。

每个场景都跑两遍：**旧形状（每发射器一组）** 与 **共享列表形状（每组合模式×深度状态一组）**。

| 检查 | 旧形状 | 共享列表 |
|---|---|---|
| A 列表完整性（无重复 / 无丢失 / 无越界） | PASS | PASS |
| B 组内深度顺序（远 → 近，0 次 bin 倒挂） | PASS | PASS |
| C **跨发射器交错**（组内发射器切换次数） | **FAIL（预期失败基线）**：13 条目只有 **1** 次切换 = 两个整块 | **PASS**：13 条目 **10** 次切换 = 真正交错 |
| D 越界写入（组尾之后的 sentinel 区） | PASS | PASS |
| E 相机平移后的深度顺序 | — | PASS |
| F 相机平移确实改变了顺序 | — | PASS |

场景 ② 的 C：旧形状 557 条目只有 **1** 次切换，共享列表 **317** 次切换。
场景 ③ 的 C：旧形状 **1** 次，共享列表 **7** 次。

> 旧形状的 C 是**预期失败基线**：它就是共享列表要修的那个现象，
> 探针把它单列为 EXPECTED-FAIL，不计入失败数。

---

## 3. 查出来的真缺陷：排序缓冲的容量门禁

**现象**：`CreateSortResources()` **逐个**覆盖成员
（`sortSlotBuffer` / `sortKeyBuffer` / `sortSortedSlotBuffer` / `sortBinBuffer` / `sortRankBuffer`），
视图（SRV / UAV）是随后才建的。任何一步失败都会让成员处于**半建状态**，
而 `Draw()` 的 catch 只把 `sortCapacity` 置 0。

**为什么危险**：`sortReady` 当时**只查指针非空**。
于是可能出现「缓冲是**上一帧那批更小的**、成员却都在」的组合：
`sortCapacity` 被清零，但旧缓冲还在，
`sortReady` 判定为真，组级 draw 用**新的 `group.totalEntries`** 去读**旧的、更短的列表**
⇒ 顶点着色器读到列表末尾之外。

**共享列表打开后这个风险变大**：组的长度从「一个发射器的配额」变成「组内配额之和」，
组更容易比上一帧的缓冲长。

**处置（两处，最小改动）**：

1. `CreateSortResources()` 改成**事务式**：缓冲与视图先建在局部变量里，
   **全部成功之后**才交给成员。失败时成员保持上一帧的完整状态。
2. 新增 `GPUParticles::SortResourcesUsable(a_maxEntries)`，
   `sortReady` 改为同时要求：
   - `sortCapacity >= 本帧最大组的 totalEntries`（**容量门禁**），
   - 每个缓冲的 SRV / UAV **齐全**（缺视图 = pass 写不进去 = 排序等于没跑）。

   不满足 ⇒ `sortReady` 为假 ⇒ 该组**不进入排序也不进入组级 draw**，
   发射器退回 **additive**（既有兜底路径），并打**一次**日志。

---

## 4. 恢复后的代价（有数字，不是「没有额外开销」）

| 项 | 每发射器一组（停用期） | 共享列表（恢复后） |
|---|---|---|
| 每帧 dispatch 数 | `4m`（m = 参与排序的发射器数） | `3m + 1`（每发射器 build + histogram + scatter，每**组**一次 scan） |
| 直方图 / 每桶计数器清零 | 每发射器一次 | 每**组**一次 |
| 排序列表长度 | `max(单发射器配额)` | `max(组内配额之和)` |
| 三张列表的显存 | `max(单发射器配额) × 12 B` | `max(组内配额之和) × 12 B` |

探针实测的 dispatch 线程数（256 线程 / workgroup）：

| 场景 | 旧形状 | 共享列表 | 差 |
|---|---|---|---|
| ① 8+5+3（2 组） | 3072 | 2816 | −256 |
| ② 257+300+100（2 组） | 4608 | 4352 | −256 |
| ③ 4+0+6（1 组） | 2048 | 1792 | −256 |

每省下一个 scan 就是 −256 线程（场景 ① 是 3 组 → 2 组）。

**显存是变大的一边**：共享列表的列表长度从「最大单发射器配额」变成「最大组合配额」。
1M 池、单发射器 4096 槽、全部 alpha 发射器同组 ⇒
三张列表从 `4096 × 12 B ≈ 48 KB` 变成 `1M × 12 B ≈ 12 MB`。
**这是真实开销，不是「没有额外开销」。**

---

## 5. 证据

### 5.1 编译期

| 门禁 | 结果 |
|---|---|
| `tools\cs-build-task.bat` | 见 §5.3 |
| shader 校验（`cs-check-shaders.bat`） | **未跑**：本轮**没有改任何 `.hlsl`**，shader stage 列表不变 |
| feature 版本 | `1-7-0` → **`1-7-1`**（排序路径变更 ⇒ 数据包必须跟着走） |

### 5.2 代码层

- `GPUParticles::BuildRenderGroups()`：合并查找恢复为**活代码**（`#if 0` / `#else` 整块删除）。
- `GPUParticles::CreateSortResources()`：事务式创建。
- `GPUParticles::SortResourcesUsable()`：新增；`sortReady` 用它做容量 + 视图门禁。
- `src/Features/GPUParticles.h`：新增 `SortResourcesUsable()` 声明；
  注释里「共享列表已停用 / `groupEntryBase` 恒为 0」的说法同步更正。

### 5.3 实机（**待用户执行**）

| # | 操作 | 期望现象 |
|---|---|---|
| 1 | 进任意存档 | 不崩，画面正常 |
| 2 | 两个 `BlendMode = Alpha` 发射器，**同位置**发射，粒子互相重叠 | **按深度交错**：近处的粒子压在远处粒子之上，两个源不再是「一个整块盖住另一个」 |
| 3 | 两个发射器沿视线**前后拉开** | 近处的 A 压住远处的 B，**且**远处的 B 压住更近的 C —— 不再由发射器加载顺序决定 |
| 4 | 面板关掉 `Depth Sort` | 整个发射器退回 additive，并打出**一次**日志 `The depth sort is unavailable ...` |
| 5 | `Premultiplied` 发射器 | 与 `Alpha` 一致 |
| 6 | `Additive` 发射器 | 亮度与观感与之前一致（无回归） |
| 7 | 日志 | 应出现 `Loaded N emitter sprite(s) into a WxH texture array with M mip level(s)`；**不应**出现 `The depth sort is unavailable`、**不应**出现 `could not be prepared for the texture array` |
| 8 | 帧率 | **无实机数据**。dispatch 变少（`4m → 3m+1`），但排序列表变长 ⇒ 显存与带宽上升；净效果**待实测**，本轮不声称任何帧率结论 |

> 第 8 条**没有**实机数据支撑。只记录「两个方向相反的变化」，**不声称**掉帧或不掉帧。

---

## 6. 回链

- 设计文档：[深度排序与 Alpha 混合](../design/depth-sorting.md)
- 混合模式的语义与取舍：[blending-modes.md](./blending-modes.md)
- 渲染状态备份（组级 draw 依赖它自己绑常量缓冲）：[deferred-state-backup.md](./deferred-state-backup.md)
- 排序键为什么用径向距离：[camera-space-saga.md](./camera-space-saga.md)

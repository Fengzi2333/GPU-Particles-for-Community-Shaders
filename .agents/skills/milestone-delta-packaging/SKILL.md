---
name: milestone-delta-packaging
description: 阶段性成果增量打包规范。凡完成阶段性开发成果或需要交付用户实机验证时，只打包本阶段实际变更或新增的运行期文件为可部署增量 ZIP。
---

# 阶段性成果增量打包规范（Milestone Delta Packaging）

## 何时触发
- 完成一个阶段的开发并已通过离线门禁（`cs-build-task.bat` + `cs-check-shaders.bat` + `cs-prepare-shaders.bat` + 相关 WARP 回归）；
- 需要向用户交付可覆盖测试包，或为当前里程碑留档。

## 核心规则：只打包已变更文件
1. **严格增量**：ZIP 内**只包含本阶段实际修改或新增的运行期文件**（例如变更后的 `CommunityShaders.dll`、本阶段新增或修改的 `.hlsl` / `.hlsli`、`GPUParticles.ini`、更新过的 `en.json` 或新增示例 `.ini`）。
   - **禁止**把未变更的旧基线 shader、贴图、其他未改动 INI 全部塞进阶段性增量包。
2. **新 Feature 必配测试用例**：若本阶段写了新的 feature，增量包内必须随包配上针对该新 feature 的最小可运行测试用例（例如独立的测试发射器 `.ini`，放于 `SKSE/Plugins/GPUParticles/Emitters/<feature>_test.ini`，优先零外部贴图依赖），确保用户装包后可直接进游戏验证效果。编写测试 `.ini` 时注意 `[Appearance]` 的 `Color0..3` 为 **0–255 RGBA**（不是 0–1），只有 `[Material]` 的 `BaseColor` / `EmissionColor` 才是 0–1。
2. **保持游戏 `Data/` 目录布局**：
   - `SKSE/Plugins/CommunityShaders.dll`
   - `Shaders/Features/GPUParticles.ini`
   - `Shaders/GPUParticles/<changed-or-new-shader>`
   - `Shaders/<OtherFeature>/<changed-or-new-shader>`（如有跨 feature 改动，如 `LightLimitFix/ClusterCullingCS.hlsl`）
   - `SKSE/Plugins/CommunityShaders/Translations/en.json`（仅当本阶段更新过翻译键时）
3. **输出路径与命名**：
   - 输出到 `CommunityShaders/build/ALL/GPUParticles-<version>-<tag>-Delta.zip`（例如 `GPUParticles-1-26-0-F3-Phase1-Delta.zip`）。
4. **打包前一致性校验**：
   - `CommunityShaders/build/ALL/Release/CommunityShaders.dll` 与 `build/ALL/aio/SKSE/Plugins/CommunityShaders.dll` 字节一致；
   - 所有变更 shader 已通过 `tools\cs-prepare-shaders.bat` 同步进 `build/ALL/aio/Shaders/` 且与源码字节一致；
   - 若修改过 i18n（`extract-i18n.py --write`），`en.json` 取自最新的 `CommunityShaders/package/SKSE/Plugins/CommunityShaders/Translations/en.json`；
   - 若新增或修改了跨 feature shader，同步更新 `tools/cs-build-gpuparticles-addon.bat` 的校验与拷贝列表。
5. **交付汇报**：
   - 列出 ZIP 完整路径、包含的全部文件条目、总字节数与 SHA-256；
   - 明确说明该增量包应覆盖在哪个基线版本之上，以及是否经过实机验证（离线通过不等于实机生效）。

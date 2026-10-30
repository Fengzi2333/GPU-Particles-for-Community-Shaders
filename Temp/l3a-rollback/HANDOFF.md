# L3a 回滚交接说明

回滚目标：把 `CommunityShaders/src/Features/GPUParticles.*`、`features/GPUParticles/**`、
`tools/cs-check-shaders.bat`、`tools/gpuparticles-regression/**`、`en.json`
恢复到 **2026-10-29 14:15 之前** 的字节状态，同时保留更早的全部未提交修改。

回滚方式：不使用 `git reset` / `git restore`（这些文件的改前状态是 dirty/untracked，
不在 git 里）。恢复来源是 **会话日志里的改前读取记录** + **逐条 edit 调用的逆应用**。

---

## 1. 恢复结果（10 个文件，全部通过验证）

| 文件 | 恢复后 SHA256 | 字节数 |
|---|---|---|
| `CommunityShaders/src/Features/GPUParticles.cpp` | `FFF93558E8819F9E1F5C3C741B5B0AD2136E69A08A6A726A39C3C5DA1CDD3789` | 421889 |
| `CommunityShaders/src/Features/GPUParticles.h` | `E2AE0183570CA49196E9CE25449A2F04C3EFA78575C84023FE5B03709BD3D1B9` | 149736 |
| `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl` | `48A65C63323C3C3EF835B36B74F7DAA229B1B6870B9683190F36F730D2675509` | 37640 |
| `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleLighting.hlsli` | `20448885A14BB2A1F9DB7FC694DB9EC5F6D58E83E5AFF2FEEB3593545396670C` | 19132 |
| `CommunityShaders/package/SKSE/Plugins/CommunityShaders/Translations/en.json` | `BEF9009F7730A65FFFE07718F09426F2E9826A8E3721316557986DD28975E86E` | 220244 |
| `tools/cs-check-shaders.bat` | `B6F8A231F7246DAED354E3AC5D731FF2EEF430057C5A80DCFFD9E5D98534FD2F` | 10201 |
| `tools/gpuparticles-regression/lighting_probe.cpp` | `0FB889765054260F01E34A98BB2E0DDE796ED693DC0AA4522E1C2AC2C587904A` | 87146 |
| `tools/gpuparticles-regression/lighting_probe.hlsl` | `1F9CA45F257978BADDA5C9E43D66D3E645015955D011871E6527E058DD7A7B04` | 16395 |
| `tools/gpuparticles-regression/run_lighting_probe.ps1` | `6D1519E9906147FAFFC344AE332715A060060E8E3F8941BF8D41AD5871AC6AE6` | 14080 |
| `tools/gpuparticles-regression/run_all_regressions.ps1` | `B004DC80FD468F1B0CB169583FCF6366CF04EAB91E9CBE69EC9E441E56DFF646` | 3418 |

打包树里的 shader 副本已同步（它们是源码的逐字节拷贝）：
`build/ALL/aio/Shaders/{GPUParticles/ParticleLighting.hlsli, GPUParticles/RenderPS.hlsl,
Common/Spherical Harmonics/SphericalHarmonics.hlsli}` 与
`build/ALL/zip/Shaders/Common/Spherical Harmonics/SphericalHarmonics.hlsli`。

---

## 2. 验证（脚本在 `Temp/l3a-rollback/`）

`verify_final.ps1` —— 全部通过：

1. **改前读取逐行比对**：L3a 动手前的 read 结果（按 toolCallId 索引）与恢复文件逐行对比，
   共 **4063 行，0 处不同**（GPUParticles.cpp 970、RenderPS.hlsl 644、
   ParticleLighting.hlsli 359、cs-check-shaders.bat 137、lighting_probe.cpp 1255、
   lighting_probe.hlsl 304、run_lighting_probe.ps1 300、run_all_regressions.ps1 94）。
2. **改前字节数/行数**（会话 L92 的记录）：`lighting_probe.cpp` 87146 字节 / 1716 行、
   `lighting_probe.hlsl` 16395 字节 / 304 行 —— **完全吻合**。
3. **改前行尾计数**（会话 L103 的记录）：11 个文件的 CRLF/LF 计数 —— **全部吻合**，
   BOM 未变。
4. **两轮全部 edit 调用**：111 条调用（round-1 快照 + round-2 快照 L85–L244），
   每条「写下的新文本」都已从文件中消失 —— **全部通过**。

`rebuild_pre_l3a.ps1` —— 把改前 read 结果重建成整文件再逐字节比对：
`cs-check-shaders.bat`、`run_all_regressions.ps1`、`run_lighting_probe.ps1`、
`lighting_probe.hlsl` —— **与恢复文件完全相同**。

`check_packaged_tree.ps1` —— 三棵打包树（`aio` / `aio-no-gpuparticles` / `zip`）
与源码树逐文件比对：**0 处不同**。

**结论**：这 10 个文件的当前字节 = 2026-10-29 14:15 之前的字节。

---

## 3. 未删除的文件（必须人工处理）

删除通道不可用（Windows `mavis-trash` 启动器缺失，策略禁止改用永久删除），以下
**L3a 工作新增的文件仍在磁盘上**，需要人工删除：

| 路径 | 说明 |
|---|---|
| `CommunityShaders/src/Features/IBLAvailability.h` | L3a 新增的 C++ 头 |
| `tools/gpuparticles-regression/ibl_availability_probe.cpp` | L3a 新增的探针 |
| `tools/gpuparticles-regression/run_ibl_availability_probe.ps1` | L3a 新增的探针脚本 |
| `Temp/l3a-review/` | L3a 的审查工装目录（含 `isotropic.cpp` 等 70+ 文件） |
| `black` / `channel-black` / `dc` / `near-zero-l1` | 仓库根的 4 个 digest（各 12896 字节） |

恢复后的生产源码已不再引用这 3 个新增文件；仅把未引用头文件留在源码树中，并不能据此断言它的逻辑会被编入 DLL。它们仍是截止时间后新增、尚未删除的残留，完整文件状态回退仍需清理。

---

## 4. 仍是 L3a 版本的构建产物（无法凭日志还原字节）

这些是**编译产物**，源码回滚不会改变它们；要让它们与回滚后的源码一致，需要重新构建：

- `CommunityShaders/build/ALL/aio/SKSE/Plugins/CommunityShaders.dll` / `.pdb`
  （2026-10-29 16:11）—— PDB 里含 `IBLAvailability` ×13、`kPerFrameFlagIblAvailable` ×2，
  **确认是 L3a 构建**。
- `CommunityShaders/build/ALL/Release/CommunityShaders.dll` / `.pdb`（同上）
- `CommunityShaders/build/ALL/zip/SKSE/Plugins/CommunityShaders.dll` / `.pdb`（16:16）
- `tools/gpuparticles-regression/build/`（68 个文件）与 `logs/`（11 个文件）
- 仓库根 `_shader-check.log`（10-29 16:12，含 `RENDER_PS_IBL_PLAIN_EXIT`）

**交付树 `build/ALL/gpuparticles-addon/` 不受影响**：它的 DLL 是 10-28 23:02 的
（早于 L3a），三个受影响文件已与恢复后的源码逐字节相同。

历史 DLL/PDB 的原始字节未找到，重新构建只能生成与恢复源码对应的新产物，不等于恢复截止时间前的二进制字节。本次未重新构建，也未重写旧 addon。是否重新构建并同步产物，需用户选择。

父会话独立核对：10 份恢复文件 SHA256 全部匹配上表；IBL.cpp / IBL.h / 共享 SphericalHarmonics.hlsli 与已确认的截止前干净 Git 基线一致；生产源码的新增 IBL 符号仅在残留未引用头中出现。父尝试复跑完整 verify_final.ps1 / check_packaged_tree.ps1 时被系统未签名脚本策略阻止，未修改执行策略或绕过；因此本节完整脚本结果属于恢复 Agent 的检查报告，不表述为父复跑通过。

---

## 5. 工具脚本（`Temp/l3a-rollback/`，全部新增、均为只读检查或幂等同步）

| 脚本 | 作用 |
|---|---|
| `verify_final.ps1` | 主验证：改前读取比对 + 字节数/行数 + 行尾 + 全部 edit 调用 |
| `rebuild_pre_l3a.ps1` | 把改前 read 结果重建成整文件，逐字节比对 |
| `check_packaged_tree.ps1` | 三棵打包树 vs 源码树 |
| `check_spherical_harmonics.ps1` | 证明打包副本是 L3a 版 |
| `sync_packaged_tree.ps1` | 把恢复后的源码写进打包树（幂等） |
| `extract_l3a_edits.ps1` / `l3a-edit-calls.json` | 提取两轮全部 edit/write 调用 |
| `list_shell_calls.ps1` / `list_big_reads.ps1` / `show_results.ps1` | 日志勘查 |
| `check_against_session_facts.ps1` / `check_against_pre_reads.ps1` / `check_all_edit_calls.ps1` / `check_last_two.ps1` | 分项检查 |
| `backup/` + `manifest-current-bytes.txt` | 恢复前的字节副本与清单（可复现回退） |

会话日志（只读，未修改）：
`C:\Users\14844\.minimax\v2\sessions\2026\10\29\06-38-32-811-session_bXZzX2M2MmI3ZGExNDlhNjQ2ZmQ4OTcwMjg0ZTdiYzY2OThh\snapshots\`
- `g000000000000--ctx_10c993ec-...jsonl` —— round 1（L3a 实现）
- `g000000000001--ctx_345bbb95-...jsonl` —— round 2（P2 修复，L85–L244）+ 本次回滚记录

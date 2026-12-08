Scriptname GPUParticles Hidden

; 在目标（或节点）上播放一次性爆发/带 TTL 的特效，发射即忘；返回是否通过同步预检并入队
Bool Function PlayOneShot(String asPreset, ObjectReference akTarget, String asNodeName = "", Float afDuration = -1.0) global native

; 在指定世界坐标播放一次性特效，免去 CK 中额外 PlaceAtMe 隐形 XMarker
Bool Function PlayOneShotAtPosition(String asPreset, Float afX, Float afY, Float afZ, Float afDuration = -1.0) global native

; 按 (akTarget, asTag) 幂等附着持续型粒子；同 key 重复调用覆盖原实例，宿主卸载自动回收
Bool Function Attach(String asPreset, ObjectReference akTarget, String asNodeName, String asTag) global native

; 停止指定 (akTarget, asTag) 实例；abDrain = true 时停发并自然消散，false 时强杀清零
Bool Function Detach(ObjectReference akTarget, String asTag, Bool abDrain = true) global native

; 对已附着实例手动触发一次爆发（aiCount <= 0 使用原型默认爆发量：[Burst] Count，未设置或为 0 时为 32，均不超过 MaxParticles）；与 Detach 相同，返回是否已入队，不表示该标签已附着
Bool Function TriggerBurst(ObjectReference akTarget, String asTag, Int aiCount = -1) global native

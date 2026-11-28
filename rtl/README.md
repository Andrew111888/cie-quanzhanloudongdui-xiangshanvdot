# 生成RTL

| 文件 | 用途 |
|---|---|
| VdotAccRetimedDatapath.sv | 八项验收构建的两级点积与累加算术模块 |
| VIMacU.sv | 同次整核生成的向量乘法执行单元包装器 |
| provenance.json | 上述模块、补丁和实际构建的摘要 |
| baseline/ | 原两级平衡归约实现，仅用于结构、资源和历史波形对照 |

两个模块逐字节复制自八项验收整核构建。两条指令共用此模块，普通vdot选择累加输入0，累加变体选择旧目标低32位。源代码见[香山补丁](../patches/xiangshan.patch)和[完整修改文件](../src/Vdot.scala)。

共享整数乘法和打包权重的新版RTL由[增量补丁](../patches/vector-dot/xiangshan-int4.patch)及[构建说明](../docs/环境部署.md#共享向量乘法扩展构建)生成。

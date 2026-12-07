# 仪器内运行的 Qt C++ 分析模块

把 `microbe_analysis/` 编入仪器的 Qt 工程。程序在仪器内计算或接收指标、组装提示词，并用 Qt Network 直接访问 AI 提供方的 `/chat/completions`。运行依赖为 Qt Core、Qt Network 和系统可用的 TLS 后端。`gui` 和 `demo` 是独立示例，仪器工程只需 `microbe_analysis/`。

## 接入 qmake 工程

在仪器 `.pro` 中引入源码。Qt 5.15 工程使用 C++11 或更高，Qt 6 工程使用 C++17 或更高。

```qmake
include($$PWD/microbe_analysis/microbe_analysis.pri)
```

模块可以先调用 `Microbe::calculate()` 得到完全本地的指标，也可以直接调用异步接口。示例中的 `engine` 需要在应用的 Qt 事件循环中存活到收到回调。由仪器的配置层把服务地址、模型和 Key 交给模块。

```cpp
#include "engine.h"

auto *engine = new Microbe::Engine(this);
connect(engine, &Microbe::Engine::finished, this, [](const Microbe::Result &result) {
    // result.report.evaluation、result.report.guidance 供仪器界面显示。
    // result.status 区分 AI 成功、本地计算、降级、输入错误和取消。
    // result.local.metrics 包含指标，result.speciesEvaluations 包含逐物种结果。
});

Microbe::Sample sample;
sample.id = QStringLiteral("demo");
sample.unit = QStringLiteral("10^6个/L");
sample.species = {{QStringLiteral("钟虫"), 0.6}, {QStringLiteral("轮虫"), 0.4}};
sample.measuredCount = 102;
// 仪器已计算的指标可逐项传入，模块会使用该值并标注来源。
// sample.instrumentMetrics.insert(QStringLiteral("shannon_h"), instrumentH);

Microbe::AiConfig config;
config.endpoint = QUrl(qEnvironmentVariable("MICROBE_AI_BASE_URL"));
config.model = qEnvironmentVariable("MICROBE_AI_MODEL");
config.apiKey = qgetenv("MICROBE_AI_KEY");
const QString id = engine->analyze(sample, config);
// engine->cancel(id);
```

### 指标与输入约定

| 输入 | 处理方式 |
|---|---|
| `species` | 本次检出的物种浓度。同一份样本使用同一单位，值须非负，0 浓度不计入检出物种。 |
| `measuredCount` | 原始实测个体数之和。D 使用 `(S-1)/ln(N)`，无有效计数且无仪器 D 时，保留空值。 |
| `instrumentMetrics` | 可逐项传入 `shannon_h`、`margalef_d`、`pielou_j`、`dominant`、`absolute`。前三项支持 `null` 明确表示不可用。未传项按公式补算，JSON 标明来源。 |
| `occurrenceFrequency` | 检出物种出现频率 `f_i`，可选。提供时须覆盖全部检出物种，数值使用 0 到 1 的比例。单次样本缺省为 1。优势度 `Y = p_i × f_i` 达到 `0.02` 即为优势种。 |
| `previousSpecies`、`percentChanges` | 上次同单位浓度，或仪器已算出的变化百分比。相同物种优先使用仪器提供的变化。未给基准时，模型应明确说明数据不足。 |

H′ 使用样本内相对丰度求和，J 使用 `H′/ln(S)`。按 8 月 17 日判定表用未舍入值判级。

| 指标 | 差 | 中 | 良 | 优 |
|---|---|---|---|---|
| H′ | `<1.0` | `[1.0,1.5)` | `[1.5,3.0)` | `≥3.0` |
| D | `<1.5` | `[1.5,2.5)` | `[2.5,4.0)` | `≥4.0` |
| J | `<0.4` | `[0.4,0.6)` | `[0.6,0.8)` | `[0.8,1.0)` |

判定表给 J 的最高档写了 `<1`，所以 `J=1` 保留数值且等级为空。只有一种物种时，J 不可由公式计算。

仪器导出的 `parallelData` 可以由 `readParallelCsv()` 和 `sampleFromParallelRecord()` 读取。同批 `measureData` 可选，由 `readMeasurementCounts()` 读取后按统计组别合并。分组少一条计数时保留 D 缺失状态。若已从仪器获得总数，也可在“详情”中另起一行填 `实测个体总数：102`。早期旧版统计详情会给出格式错误。

### AI 调用和返回

配置的接口地址应是仪器获准使用的 AI 提供方，例如带 `/v1` 的兼容接口前缀，或完整的 `…/chat/completions`。模块使用 `Authorization: Bearer <Key>`，不将 Key 写入文件、提示词或返回结果。生产接口走 HTTPS，证书由 Qt 的 TLS 后端验证。只在本地联调时可显式开启 `allowLoopbackHttp`。

第一阶段生成逐物种评价，校验名称、完整覆盖、字段及字数。第二阶段把首轮结果和原始结构化证据一起发给模型，校验两段输出。`evaluation` 最多 100 字，涵盖运行状态、变化趋势及预测或证据不足说明。`guidance` 最多 50 字，聚焦运行调整或复核措施。字数含标点与数字，标题另由应用生成。输出不附参考来源。请求模板和解析器位于 `reporting.cpp`，可通过 `additionalInstructions` 添加仪器侧提示。网关只支持提示词约束时，可将 `requestJsonMode` 设为 `false`。

可选 `knowledgePath` 接受含 `text` 字段的 UTF-8 `chunks.jsonl`，或含 `index/chunks.jsonl` 的文件夹。模块在本地择取与样本物种匹配的片段作为模型资料。同一请求等到两阶段都通过校验才返回 `success`。配置、网络、超时或模型输出失败会返回 `degraded`，附本机指标和两段本地摘要。显式取消返回 `cancelled`。

## 构建和测试

- 用 Qt Creator 打开 `qt_integration.pro`，或用目标 Qt Kit 的 `qmake` 构建后执行 `make`（MinGW 为 `mingw32-make`）。
- `MicrobeInstrumentDemo.exe` 是 Windows 演示窗口，内置合成样本，可直接点本地计算。真实 AI 测试需要在界面填写已授权的服务地址、模型和 Key。
- `microbe_demo --parallel parallel.csv --measure measure.csv --sample 97` 从仪器导出读取一条样本，在 stdout 输出 JSON。环境变量配置 AI 后才发起联网分析。退出码 `0` 为成功或本地计算、`2` 为输入错误、`3` 为 AI 降级。
- `tst_microbe_native -o -,txt` 运行 Qt 自动化测试。执行 `python tests/tls_check.py <测试程序路径> --openssl <openssl 路径>` 可另起本机 HTTPS 模拟提供方，验证证书校验和两阶段请求。该 Python 脚本用于测试，仪器部署不依赖 Python。

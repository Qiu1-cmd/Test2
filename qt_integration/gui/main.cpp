#include "engine.h"
#include "instrumentcsv.h"

#include <QJsonDocument>
#include <QtWidgets>

using namespace Microbe;

namespace {
QJsonObject demoRecord()
{
    return {{QStringLiteral("序号"), QStringLiteral("演示")},
            {QStringLiteral("详情"), QStringLiteral("楯纤虫：0.45，钟虫：0.30，轮虫：0.25。浓度单位(10^6个/L)\n实测个体总数：100")}};
}

QString metricLine(const QJsonObject &metrics)
{
    QStringList parts;
    for (const auto &item : {qMakePair(QStringLiteral("H′"), QStringLiteral("shannon_h")),
                              qMakePair(QStringLiteral("D"), QStringLiteral("margalef_d")),
                              qMakePair(QStringLiteral("J"), QStringLiteral("pielou_j"))}) {
        const auto v = metrics.value(item.second);
        const auto level = metrics.value(item.second + QStringLiteral("_grade")).toString();
        parts << QStringLiteral("%1 %2%3").arg(item.first,
            v.isDouble() ? QString::number(v.toDouble(), 'f', 3) : QStringLiteral("不可计算"),
            level.isEmpty() ? QString() : QStringLiteral("（%1）").arg(level));
    }
    return parts.join(QStringLiteral("    "));
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QWidget window;
    window.setWindowTitle(QStringLiteral("微生物分析 · 仪器集成测试"));
    window.resize(1020, 720);
    QVBoxLayout layout(&window);
    auto *title = new QLabel(QStringLiteral("微生物分析测试"));
    QFont font = title->font();
    font.setPointSize(17);
    font.setBold(true);
    title->setFont(font);
    layout.addWidget(title);

    QHBoxLayout files;
    QPushButton openParallel(QStringLiteral("导入统计 CSV")), openMeasure(QStringLiteral("导入原始计数 CSV"));
    QComboBox rows;
    QCheckBox instrumentH(QStringLiteral("采用仪器 H′"));
    files.addWidget(&openParallel);
    files.addWidget(&openMeasure);
    files.addWidget(&rows, 1);
    files.addWidget(&instrumentH);
    layout.addLayout(&files);

    QGroupBox configBox(QStringLiteral("AI 提供方"));
    QFormLayout configForm(&configBox);
    QLineEdit endpoint(qEnvironmentVariable("MICROBE_AI_BASE_URL")), model(qEnvironmentVariable("MICROBE_AI_MODEL"));
    QLineEdit key(qEnvironmentVariable("MICROBE_AI_KEY")), knowledge(qEnvironmentVariable("MICROBE_KNOWLEDGE_PATH"));
    key.setEchoMode(QLineEdit::Password);
    endpoint.setPlaceholderText(QStringLiteral("https://服务商地址/v1"));
    QCheckBox jsonMode(QStringLiteral("请求 JSON 模式"));
    jsonMode.setChecked(true);
    auto *chooseKnowledge = new QPushButton(QStringLiteral("选择文件"));
    auto *knowledgeLine = new QHBoxLayout;
    knowledgeLine->addWidget(&knowledge);
    knowledgeLine->addWidget(chooseKnowledge);
    configForm.addRow(QStringLiteral("接口地址"), &endpoint);
    configForm.addRow(QStringLiteral("模型"), &model);
    configForm.addRow(QStringLiteral("API Key"), &key);
    configForm.addRow(QStringLiteral("知识片段（选填）"), knowledgeLine);
    configForm.addRow(QString(), &jsonMode);
    layout.addWidget(&configBox);

    QPlainTextEdit source;
    source.setAccessibleName(QStringLiteral("样本详情"));
    source.setMaximumHeight(135);
    layout.addWidget(&source);
    QHBoxLayout actions;
    QPushButton local(QStringLiteral("本地计算")), run(QStringLiteral("直连 AI 分析")), cancel(QStringLiteral("取消"));
    cancel.setEnabled(false);
    actions.addWidget(&local);
    actions.addWidget(&run);
    actions.addWidget(&cancel);
    actions.addStretch();
    layout.addLayout(&actions);
    QLabel status(QStringLiteral("已载入演示数据，可直接本地计算。"));
    status.setWordWrap(true);
    layout.addWidget(&status);

    QTabWidget tabs;
    QPlainTextEdit report, raw;
    report.setReadOnly(true);
    raw.setReadOnly(true);
    tabs.addTab(&report, QStringLiteral("综合报告"));
    QTableWidget species;
    species.setColumnCount(3);
    species.setHorizontalHeaderLabels({QStringLiteral("物种"), QStringLiteral("评价"), QStringLiteral("建议")});
    species.horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    species.setEditTriggers(QAbstractItemView::NoEditTriggers);
    tabs.addTab(&species, QStringLiteral("逐物种评价"));
    tabs.addTab(&raw, QStringLiteral("原始结果"));
    layout.addWidget(&tabs, 1);

    QList<QJsonObject> records{demoRecord()};
    QMap<QString, qint64> counts;
    Engine engine;
    QString pending;
    auto showRow = [&](int index) {
        if (index >= 0 && index < records.size()) source.setPlainText(records.at(index).value(QStringLiteral("详情")).toString());
    };
    QObject::connect(&rows, QOverload<int>::of(&QComboBox::currentIndexChanged), &window, showRow);
    auto loadRows = [&] {
        rows.clear();
        for (const auto &r : records) rows.addItem(r.value(QStringLiteral("序号")).toString());
        rows.setCurrentIndex(rows.count() - 1);
    };
    loadRows();
    QObject::connect(&openParallel, &QPushButton::clicked, &window, [&] {
        const auto path = QFileDialog::getOpenFileName(&window, QStringLiteral("选择 parallelData"), {}, QStringLiteral("CSV (*.csv)"));
        if (path.isEmpty()) return;
        QString error;
        QList<QJsonObject> loaded;
        if (!readParallelCsv(path, &loaded, &error) || loaded.isEmpty()) {
            status.setText(error.isEmpty() ? QStringLiteral("CSV 没有样本") : error);
            return;
        }
        records = loaded;
        counts.clear();
        loadRows();
        status.setText(QStringLiteral("统计样本已载入。计算 D 时可导入同批原始计数，或在详情末尾填写实测个体总数。"));
    });
    QObject::connect(&openMeasure, &QPushButton::clicked, &window, [&] {
        const auto path = QFileDialog::getOpenFileName(&window, QStringLiteral("选择同一导出批次的 measureData"), {}, QStringLiteral("CSV (*.csv)"));
        if (path.isEmpty()) return;
        QMap<QString, qint64> loaded;
        QString error;
        if (!readMeasurementCounts(path, &loaded, &error)) { status.setText(error); return; }
        counts = loaded;
        status.setText(QStringLiteral("已读取 %1 条可识别的原始计数，将按统计组别匹配。").arg(counts.size()));
    });
    QObject::connect(chooseKnowledge, &QPushButton::clicked, &window, [&] {
        const auto path = QFileDialog::getOpenFileName(&window, QStringLiteral("选择知识片段"), {}, QStringLiteral("JSONL (*.jsonl)"));
        if (!path.isEmpty()) knowledge.setText(path);
    });
    auto busy = [&](bool active) {
        local.setEnabled(!active);
        run.setEnabled(!active);
        cancel.setEnabled(active);
        openParallel.setEnabled(!active);
        openMeasure.setEnabled(!active);
        rows.setEnabled(!active);
        source.setReadOnly(active);
    };
    auto start = [&](bool remote) {
        if (rows.currentIndex() < 0) return;
        auto record = records.at(rows.currentIndex());
        record.insert(QStringLiteral("详情"), source.toPlainText());
        Sample sample;
        QString error;
        if (!sampleFromParallelRecord(record, counts, &sample, &error, instrumentH.isChecked())) {
            status.setText(error);
            return;
        }
        AiConfig config;
        if (remote) {
            if (endpoint.text().trimmed().isEmpty() || model.text().trimmed().isEmpty() || key.text().trimmed().isEmpty()) {
                status.setText(QStringLiteral("直连分析需要填写 AI 接口地址、模型和 API Key。"));
                return;
            }
            config.endpoint = QUrl(endpoint.text().trimmed());
            config.model = model.text();
            config.apiKey = key.text().toUtf8();
            config.knowledgePath = knowledge.text().trimmed();
            config.requestJsonMode = jsonMode.isChecked();
        }
        status.setText(remote ? QStringLiteral("正在直连 AI 生成评价和建议…") : QStringLiteral("正在计算指标…"));
        report.clear();
        raw.clear();
        species.setRowCount(0);
        busy(true);
        pending = engine.analyze(sample, config);
    };
    QObject::connect(&local, &QPushButton::clicked, &window, [&] { start(false); });
    QObject::connect(&run, &QPushButton::clicked, &window, [&] { start(true); });
    QObject::connect(&cancel, &QPushButton::clicked, &window, [&] { engine.cancel(pending); });
    const bool smoke = app.arguments().contains(QStringLiteral("--smoke"));
    QObject::connect(&engine, &Engine::finished, &window, [&](const Result &r) {
        if (r.requestId != pending) return;
        pending.clear();
        busy(false);
        QStringList state;
        if (r.status == Status::Success) state << QStringLiteral("AI 分析完成");
        if (r.status == Status::Degraded) state << QStringLiteral("AI 降级，显示本地结果");
        if (!r.message.isEmpty()) state << r.message;
        if (!r.local.metrics.isEmpty()) state << metricLine(r.local.metrics);
        state << r.local.warnings;
        status.setText(state.join(QStringLiteral("\n")));
        report.setPlainText(r.report.text());
        raw.setPlainText(QString::fromUtf8(QJsonDocument(r.toJson()).toJson()));
        for (const auto &entry : r.speciesEvaluations) {
            const int index = species.rowCount();
            species.insertRow(index);
            const auto result = entry.toObject();
            species.setItem(index, 0, new QTableWidgetItem(result.value(QStringLiteral("species")).toString()));
            species.setItem(index, 1, new QTableWidgetItem(result.value(QStringLiteral("comment")).toString()));
            species.setItem(index, 2, new QTableWidgetItem(result.value(QStringLiteral("advice")).toString()));
        }
        species.resizeRowsToContents();
        if (smoke) {
            const bool ok = r.status == Status::LocalOnly &&
                report.toPlainText().startsWith(QStringLiteral("评价结果：")) &&
                report.toPlainText().contains(QStringLiteral("指导建议：")) &&
                status.text().contains(QStringLiteral("D 0.434"));
            QTimer::singleShot(0, &window, [&app, ok] { app.exit(ok ? 0 : 1); });
        }
    });
    window.show();
    if (smoke) QTimer::singleShot(0, &local, &QPushButton::click);
    return app.exec();
}

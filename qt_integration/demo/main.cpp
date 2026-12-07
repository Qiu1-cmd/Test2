#include "engine.h"
#include "instrumentcsv.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QJsonDocument>
#include <cstdio>

using namespace Microbe;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("microbe_demo"));
    QCommandLineParser args;
    args.setApplicationDescription(QStringLiteral("Native instrument analysis. AI settings use MICROBE_AI_* environment variables."));
    args.addHelpOption();
    const QCommandLineOption parallel(QStringLiteral("parallel"), QStringLiteral("UTF-8 parallelData CSV"), QStringLiteral("file"));
    const QCommandLineOption measure(QStringLiteral("measure"), QStringLiteral("Matching UTF-8 measureData CSV"), QStringLiteral("file"));
    const QCommandLineOption row(QStringLiteral("sample"), QStringLiteral("Sample sequence number. Defaults to last row"), QStringLiteral("id"));
    const QCommandLineOption instrumentH(QStringLiteral("instrument-h"), QStringLiteral("Prefer the instrument H value"));
    const QCommandLineOption loopback(QStringLiteral("allow-loopback-http"), QStringLiteral("Enable HTTP to a local test endpoint"));
    const QCommandLineOption promptJson(QStringLiteral("prompt-json-only"), QStringLiteral("Omit provider-specific response_format"));
    args.addOptions({parallel, measure, row, instrumentH, loopback, promptJson});
    args.process(app);
    if (!args.isSet(parallel)) args.showHelp(2);

    QList<QJsonObject> records;
    QMap<QString, qint64> counts;
    QString error;
    if (!readParallelCsv(args.value(parallel), &records, &error) || records.isEmpty() ||
        (args.isSet(measure) && !readMeasurementCounts(args.value(measure), &counts, &error))) {
        std::fprintf(stderr, "%s\n", qPrintable(error.isEmpty() ? QStringLiteral("CSV has no samples") : error));
        return 2;
    }
    QJsonObject record = records.last();
    if (args.isSet(row)) {
        record = {};
        for (const auto &candidate : records) {
            if (candidate.value(QStringLiteral("序号")).toString() == args.value(row)) {
                record = candidate;
                break;
            }
        }
        if (record.isEmpty()) {
            std::fprintf(stderr, "Sample sequence number not found\n");
            return 2;
        }
    }
    Sample sample;
    if (!sampleFromParallelRecord(record, counts, &sample, &error, args.isSet(instrumentH))) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 2;
    }
    AiConfig ai;
    ai.endpoint = QUrl(qEnvironmentVariable("MICROBE_AI_BASE_URL"));
    ai.model = qEnvironmentVariable("MICROBE_AI_MODEL");
    ai.apiKey = qgetenv("MICROBE_AI_KEY");
    ai.knowledgePath = qEnvironmentVariable("MICROBE_KNOWLEDGE_PATH");
    ai.allowLoopbackHttp = args.isSet(loopback);
    ai.requestJsonMode = !args.isSet(promptJson);
    Engine engine;
    QObject::connect(&engine, &Engine::finished, &app, [&](const Result &result) {
        const auto bytes = QJsonDocument(result.toJson()).toJson();
        std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
        std::fflush(stdout);
        app.exit(result.status == Status::Degraded ? 3 : result.status == Status::InvalidInput ? 2 : 0);
    });
    engine.analyze(sample, ai);
    return app.exec();
}

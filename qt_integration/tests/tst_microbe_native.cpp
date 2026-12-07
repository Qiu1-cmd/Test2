#include "engine.h"
#include "instrumentcsv.h"

#include <QFile>
#include <QJsonDocument>
#include <QPointer>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QSignalSpy>
#include <cmath>
#include <utility>

using namespace Microbe;

namespace {
Sample fixture()
{
    Sample sample;
    sample.id = QStringLiteral("demo");
    sample.unit = QStringLiteral("10^6个/L");
    sample.species = {{QStringLiteral("钟虫"), 0.3}, {QStringLiteral("轮虫"), 4.1}, {QStringLiteral("楯纤虫"), 0.03}};
    sample.previousSpecies = {{QStringLiteral("钟虫"), 1}, {QStringLiteral("轮虫"), 1}, {QStringLiteral("楯纤虫"), 1}};
    sample.measuredCount = 102;
    return sample;
}

QString json(const QJsonObject &o) { return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)); }

QByteArray providerResponse(const QString &content)
{
    return QJsonDocument(QJsonObject{{"choices", QJsonArray{
        QJsonObject{{"finish_reason", "stop"}, {"message", QJsonObject{{"content", content}}}}
    }}}).toJson(QJsonDocument::Compact);
}

QByteArray speciesReply()
{
    QJsonArray rows;
    for (const auto &name : fixture().species.keys())
        rows.append(QJsonObject{{"species", name}, {"comment", QStringLiteral("相对丰度有变化[R1]。")},
                                {"advice", QStringLiteral("复核检测记录。")}});
    return providerResponse(json(QJsonObject{{"species_evaluations", rows}}));
}

QByteArray reportReply()
{
    return providerResponse(json(QJsonObject{{"evaluation", QStringLiteral("群落有变化，趋势需复核[R2]。")},
                                            {"guidance", QStringLiteral("核对近期运行记录。")}}));
}

struct Request { QByteArray method; QByteArray path; QByteArray auth; QJsonObject body; };
struct MockResponse {
    MockResponse(int status, QByteArray body, bool hold, QByteArray extra)
        : status(status), body(std::move(body)), hold(hold), extra(std::move(extra)) {}
    int status;
    QByteArray body;
    bool hold;
    QByteArray extra;
};

class Provider : public QTcpServer {
public:
    explicit Provider(QList<MockResponse> responses) : responses_(std::move(responses))
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (hasPendingConnections()) {
                auto *socket = nextPendingConnection();
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                const auto bytes = QSharedPointer<QByteArray>::create();
                connect(socket, &QTcpSocket::readyRead, this, [this, socket, bytes] { onData(socket, *bytes); });
            }
        });
        listen(QHostAddress::LocalHost);
    }

    AiConfig config() const
    {
        AiConfig config;
        config.endpoint = QUrl(QStringLiteral("http://127.0.0.1:%1/v1").arg(serverPort()));
        config.apiKey = "mock-key-not-for-production";
        config.model = QStringLiteral("mock-model");
        config.allowLoopbackHttp = true;
        config.timeoutMs = 2000;
        return config;
    }

    QList<Request> requests;

private:
    void onData(QTcpSocket *socket, QByteArray &bytes)
    {
        bytes += socket->readAll();
        const int end = int(bytes.indexOf("\r\n\r\n"));
        if (end < 0 || socket->property("handled").toBool()) return;
        const auto lines = bytes.left(end).split('\n');
        const auto start = lines.first().split(' ');
        Request request;
        request.method = start.value(0);
        request.path = start.value(1);
        int length = 0;
        for (const auto &line : lines) {
            const auto key = line.left(line.indexOf(':')).toLower();
            const auto value = line.mid(line.indexOf(':') + 1).trimmed();
            if (key == "authorization") request.auth = value;
            if (key == "content-length") length = value.toInt();
        }
        if (bytes.size() - end - 4 < length) return;
        socket->setProperty("handled", true);
        request.body = QJsonDocument::fromJson(bytes.mid(end + 4, length)).object();
        requests.append(request);
        const auto response = responses_.value(requests.size() - 1, MockResponse{500, "unexpected", false, {}});
        if (response.hold) return;
        const QByteArray headers = "HTTP/1.1 " + QByteArray::number(response.status) + " Test\r\n"
            "Connection: close\r\nContent-Type: application/json\r\nContent-Length: " +
            QByteArray::number(response.body.size()) + "\r\n" + response.extra + "\r\n";
        socket->write(headers + response.body);
        socket->disconnectFromHost();
    }

    QList<MockResponse> responses_;
};

Result resultAt(const QSignalSpy &spy, int index = 0) { return qvariant_cast<Result>(spy.at(index).at(0)); }

void write(const QString &path, const QString &data)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data.toUtf8()) < 0) qFatal("Cannot create test fixture");
}
}

class TestNative : public QObject {
    Q_OBJECT
private slots:
    void metrics()
    {
        auto sample = fixture();
        sample.species = {{"A", 4}, {"B", 96}};
        sample.previousSpecies.clear();
        sample.occurrenceFrequency = {{"A", 0.5}, {"B", 1}};
        LocalResult result;
        QVERIFY(calculate(sample, &result));
        QCOMPARE(result.metrics.value("margalef_d").toDouble(), 1.0 / std::log(102.0));
        QCOMPARE(result.metrics.value("margalef_d_grade").toString(), QStringLiteral("差"));
        QVERIFY(result.metrics.value("dominant").toArray().contains(QJsonValue(QStringLiteral("A"))));
        QVERIFY(std::abs(result.metrics.value("shannon_h").toDouble() - 0.167944147734173) < 1e-12);
        QCOMPARE(grade("shannon_h", 1.0), QStringLiteral("中"));
        QCOMPARE(grade("shannon_h", 1.5), QStringLiteral("良"));
        QCOMPARE(grade("shannon_h", 3.0), QStringLiteral("优"));
        QCOMPARE(grade("margalef_d", 1.5), QStringLiteral("中"));
        QCOMPARE(grade("margalef_d", 2.5), QStringLiteral("良"));
        QCOMPARE(grade("margalef_d", 4.0), QStringLiteral("优"));
        QCOMPARE(grade("pielou_j", 0.4), QStringLiteral("中"));
        QCOMPARE(grade("pielou_j", 0.6), QStringLiteral("良"));
        QCOMPARE(grade("pielou_j", 0.8), QStringLiteral("优"));
        QVERIFY(grade("pielou_j", 1).isEmpty());
    }

    void missingCountsAndOverrides()
    {
        auto sample = fixture();
        sample.measuredCount = -1;
        LocalResult result;
        QVERIFY(calculate(sample, &result));
        QVERIFY(result.metrics.value("margalef_d").isNull());
        QVERIFY(!result.warnings.isEmpty());
        sample.instrumentMetrics = {{"shannon_h", 1.03}, {"margalef_d", 3.5}, {"pielou_j", 0.9},
                                    {"dominant", QJsonArray{QStringLiteral("钟虫")}}};
        QVERIFY(calculate(sample, &result));
        QCOMPARE(result.metrics.value("shannon_h").toDouble(), 1.03);
        QCOMPARE(result.metrics.value("margalef_d").toDouble(), 3.5);
        QCOMPARE(result.metrics.value("margalef_d_source").toString(), QStringLiteral("instrument"));
        QCOMPARE(result.metrics.value("pielou_j_grade").toString(), QStringLiteral("优"));
        QCOMPARE(result.metrics.value("dominant").toArray().size(), 1);
        sample.instrumentMetrics.insert("pielou_j", 1.1);
        QVERIFY(!calculate(sample, &result));
        sample.instrumentMetrics = {};
        sample.species = {{"A", 1}, {"B", 1}, {"C", 1}};
        sample.previousSpecies.clear();
        QVERIFY(calculate(sample, &result));
        QCOMPARE(result.metrics.value("pielou_j").toDouble(), 1.0);
        QVERIFY(result.metrics.value("pielou_j_grade").isNull());
        sample.species = {{"A", 1}};
        sample.measuredCount = 1;
        QVERIFY(calculate(sample, &result));
        QVERIFY(result.metrics.value("pielou_j").isNull());
        QVERIFY(result.metrics.value("margalef_d").isNull());
    }

    void trendBoundaries()
    {
        Sample sample = fixture();
        sample.percentChanges.insert(QStringLiteral("轮虫"), 300);
        LocalResult result;
        QVERIFY(calculate(sample, &result));
        QCOMPARE(result.trends.size(), 2);
        sample.percentChanges[QStringLiteral("轮虫")] = 301;
        sample.percentChanges[QStringLiteral("钟虫")] = -69.9;
        QVERIFY(calculate(sample, &result));
        QCOMPARE(result.trends.size(), 2);
        QVERIFY(!json(QJsonObject{{"t", result.trends}}).contains(QStringLiteral("钟虫急速变少")));
    }

    void csvJoinsRawCounts()
    {
        QTemporaryDir temp;
        const auto parallel = temp.filePath("parallel.csv");
        const auto measure = temp.filePath("measure.csv");
        write(parallel, QString(QChar(0xfeff)) + QStringLiteral(
            "序号,统计时间,统计组别,多样性指数,详情\r\n"
            "97,2026-11-18 13:38:20,312、313、314,0.86,\"钟虫：0.5，轮虫：0.5。浓度单位(10^6个/L)\r\n较上次变化：钟虫-70.0%，轮虫+301%\"\r\n"));
        write(measure, QStringLiteral("序号,测试时间,详情\n312,2026-11-18,钟虫：3个。\n313,2026-11-18,轮虫：1个。\n"
                                     "314,2026-11-18,\"钟虫：42个；轮虫：56个。\n种类数S=2\"\n"));
        QList<QJsonObject> records;
        QMap<QString, qint64> counts;
        QString error;
        QVERIFY2(readParallelCsv(parallel, &records, &error), qPrintable(error));
        QVERIFY2(readMeasurementCounts(measure, &counts, &error), qPrintable(error));
        Sample sample;
        QVERIFY2(sampleFromParallelRecord(records.first(), counts, &sample, &error, true), qPrintable(error));
        QCOMPARE(sample.measuredCount, 102);
        QCOMPARE(sample.percentChanges.value(QStringLiteral("钟虫")), -70.0);
        QCOMPARE(sample.instrumentMetrics.value("shannon_h").toDouble(), 0.86);
        counts.remove("314");
        QVERIFY(sampleFromParallelRecord(records.first(), counts, &sample, &error));
        QCOMPARE(sample.measuredCount, -1);
        QVERIFY(sample.instrumentMetrics.isEmpty());
        auto invalid = records.first();
        invalid.insert(QStringLiteral("详情"), QStringLiteral("统计序号：示例"));
        QVERIFY(!sampleFromParallelRecord(invalid, counts, &sample, &error));
    }

    void csvRejectsBrokenInput()
    {
        QTemporaryDir temp;
        const auto path = temp.filePath("bad.csv");
        write(path, QStringLiteral("序号,统计时间,详情\r\n1,2026-11-18,\"未闭合\r\n"));
        QList<QJsonObject> rows;
        QVERIFY(!readParallelCsv(path, &rows));
        QVERIFY(rows.isEmpty());
    }

    void reportContract()
    {
        Report report;
        const QString full = json({{"evaluation", QString(100, QChar(0x4e00))}, {"guidance", QString(50, QChar(0x4e8c))}});
        QVERIFY(parseReportResponse(full, &report));
        QVERIFY(!parseReportResponse(json({{"evaluation", QString(101, QChar(0x4e00))}, {"guidance", "test"}}), &report));
        QVERIFY(!parseReportResponse(json({{"evaluation", "test"}, {"guidance", QString(51, QChar(0x4e8c))}}), &report));
        QVERIFY(!parseReportResponse(QStringLiteral("{\"evaluation\": 6, \"guidance\": \"one\"}"), &report));
        QVERIFY(!parseReportResponse(QStringLiteral("{\"evaluation\": \"abc\", \"guidance\": \"https://x\"}"), &report));
        const auto citations = json({{"evaluation", QStringLiteral("本次需要复核[R1]。参考来源：旧报告")},
                                     {"guidance", QStringLiteral("据《旧书》第3页，核对数据。")}});
        QVERIFY(parseReportResponse("```json\n" + citations + "\n```", &report));
        QCOMPARE(report.evaluation, QStringLiteral("本次需要复核。"));
        QCOMPARE(report.guidance, QStringLiteral("核对数据。"));
    }

    void twoStageDirect()
    {
        QTemporaryDir temp;
        const auto knowledge = temp.filePath("chunks.jsonl");
        write(knowledge, QStringLiteral("{\"text\":\"钟虫联调资料\"}\n{\"text\":\"无关样例\"}\n"));
        Provider ai({{200, speciesReply(), false, {}}, {200, reportReply(), false, {}}});
        auto config = ai.config();
        config.knowledgePath = knowledge;
        config.additionalInstructions = QStringLiteral("优先说明采样间隔");
        Engine engine;
        QSignalSpy spy(&engine, &Engine::finished);
        const auto id = engine.analyze(fixture(), config);
        QTRY_COMPARE(spy.size(), 1);
        const auto result = resultAt(spy);
        QCOMPARE(result.requestId, id);
        QCOMPARE(result.status, Status::Success);
        QCOMPARE(ai.requests.size(), 2);
        for (const auto &request : ai.requests) {
            QCOMPARE(request.method, QByteArray("POST"));
            QCOMPARE(request.path, QByteArray("/v1/chat/completions"));
            QCOMPARE(request.auth, QByteArray("Bearer mock-key-not-for-production"));
            QCOMPARE(request.body.value("model").toString(), QStringLiteral("mock-model"));
            QVERIFY(!json(request.body).contains("mock-key-not-for-production"));
        }
        QVERIFY(json(ai.requests.first().body).contains(QStringLiteral("钟虫联调资料")));
        QVERIFY(!json(ai.requests.first().body).contains(QStringLiteral("无关样例")));
        QVERIFY(json(ai.requests.first().body).contains(QStringLiteral("优先说明采样间隔")));
        QVERIFY(json(ai.requests.last().body).contains(QStringLiteral("相对丰度有变化。")));
        QVERIFY(!result.toJson().contains("references"));
        QCOMPARE(result.speciesEvaluations.size(), 3);
        QCOMPARE(result.report.evaluation, QStringLiteral("群落有变化，趋势需复核。"));
        QCOMPARE(result.report.guidance, QStringLiteral("核对近期运行记录。"));
    }

    void failures_data()
    {
        QTest::addColumn<int>("http");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QString>("code");
        QTest::addColumn<bool>("stage2");
        QTest::newRow("auth") << 401 << QByteArray("secret error body") << QString("http") << false;
        QTest::newRow("rate-limit") << 429 << QByteArray() << QString("http") << false;
        QTest::newRow("redirect") << 302 << QByteArray() << QString("http") << false;
        QTest::newRow("broken first stage") << 200 << providerResponse("{}") << QString("species_format") << false;
        QTest::newRow("long second stage") << 200 << providerResponse(json({
            {"evaluation", QString(101, QChar(0x4e00))}, {"guidance", "test"}
        })) << QString("report_format") << true;
        QTest::newRow("large response") << 200 << QByteArray(1 << 21, 'x') << QString("response_limit") << false;
    }

    void failures()
    {
        QFETCH(int, http);
        QFETCH(QByteArray, body);
        QFETCH(QString, code);
        QFETCH(bool, stage2);
        QList<MockResponse> replies;
        if (stage2) replies.append(MockResponse{200, speciesReply(), false, {}});
        replies.append(MockResponse{http, body, false, http == 302 ? QByteArray("Location: /redirect-target\r\n") : QByteArray()});
        Provider ai(replies);
        Engine engine;
        QSignalSpy spy(&engine, &Engine::finished);
        auto config = ai.config();
        config.requestJsonMode = false;
        engine.analyze(fixture(), config);
        QTRY_COMPARE(spy.size(), 1);
        const auto result = resultAt(spy);
        QCOMPARE(result.status, Status::Degraded);
        QCOMPARE(result.code, code);
        QCOMPARE(ai.requests.size(), stage2 ? 2 : 1);
        QVERIFY(!ai.requests.first().body.contains("response_format"));
        QVERIFY(!result.message.contains("secret error body"));
        QVERIFY(result.local.metrics.value("margalef_d").isDouble());
        QVERIFY(result.report.evaluation.toUcs4().size() <= 100);
        QVERIFY(result.report.guidance.toUcs4().size() <= 50);
    }

    void localTimeoutAndCancel()
    {
        Provider ai({{200, {}, true, {}}, {200, {}, true, {}}});
        Engine engine;
        QSignalSpy spy(&engine, &Engine::finished);
        auto config = ai.config();
        config.timeoutMs = 180;
        const auto cancelled = engine.analyze(fixture(), config);
        engine.cancel(cancelled);
        engine.analyze(fixture());
        QTRY_COMPARE(spy.size(), 2);
        QCOMPARE(resultAt(spy, 0).status, Status::Cancelled);
        QCOMPARE(resultAt(spy, 1).status, Status::LocalOnly);
        QCOMPARE(ai.requests.size(), 0);
        engine.analyze(fixture(), config);
        QTRY_COMPARE(spy.size(), 3);
        QCOMPARE(resultAt(spy, 2).code, QStringLiteral("timeout"));
        QCOMPARE(ai.requests.size(), 1);
        config.timeoutMs = 3000;
        const auto afterSend = engine.analyze(fixture(), config);
        QTRY_COMPARE(ai.requests.size(), 2);
        engine.cancel(afterSend);
        QTRY_COMPARE(spy.size(), 4);
        QCOMPARE(resultAt(spy, 3).status, Status::Cancelled);
        QTest::qWait(50);
        QCOMPARE(spy.size(), 4);
    }

    void configAndInvalidSample()
    {
        Provider ai({});
        Engine engine;
        QSignalSpy spy(&engine, &Engine::finished);
        auto config = ai.config();
        config.allowLoopbackHttp = false;
        engine.analyze({}, config);
        engine.analyze(fixture(), config);
        QTRY_COMPARE(spy.size(), 2);
        QCOMPARE(resultAt(spy, 0).status, Status::InvalidInput);
        QCOMPARE(resultAt(spy, 1).code, QStringLiteral("ai_config"));
        QCOMPARE(ai.requests.size(), 0);
    }

    void overlappingRequestsKeepTheirConfiguration()
    {
        Provider first({{200, speciesReply(), false, {}}, {200, reportReply(), false, {}}});
        Provider second({{200, speciesReply(), false, {}}, {200, reportReply(), false, {}}});
        auto sample = fixture();
        auto a = first.config();
        auto b = second.config();
        b.apiKey = "another-mock-key";
        b.model = QStringLiteral("another-mock-model");
        Engine engine;
        QSignalSpy spy(&engine, &Engine::finished);
        sample.id = QStringLiteral("first");
        const auto idA = engine.analyze(sample, a);
        sample.id = QStringLiteral("second");
        const auto idB = engine.analyze(sample, b);
        QTRY_COMPARE(spy.size(), 2);
        QMap<QString, QString> ids;
        for (int i = 0; i < spy.size(); ++i) {
            const auto result = resultAt(spy, i);
            QCOMPARE(result.status, Status::Success);
            ids[result.requestId] = result.sampleId;
        }
        QCOMPARE(ids.value(idA), QStringLiteral("first"));
        QCOMPARE(ids.value(idB), QStringLiteral("second"));
        QCOMPARE(first.requests.size(), 2);
        QCOMPARE(second.requests.size(), 2);
        QCOMPARE(first.requests.last().auth, QByteArray("Bearer mock-key-not-for-production"));
        QCOMPARE(second.requests.last().auth, QByteArray("Bearer another-mock-key"));
        QCOMPARE(second.requests.last().body.value("model").toString(), QStringLiteral("another-mock-model"));
    }

    void tlsWithLocalProvider()
    {
        const auto url = qEnvironmentVariable("MICROBE_TEST_TLS_URL");
        if (url.isEmpty()) QSKIP("Set up the HTTPS provider with tls_check.py");
        const auto certs = QSslCertificate::fromPath(qEnvironmentVariable("MICROBE_TEST_TLS_CA"));
        QVERIFY(!certs.isEmpty());
        const auto saved = QSslConfiguration::defaultConfiguration();
        auto trusted = saved;
        trusted.addCaCertificates(certs);
        AiConfig config;
        config.endpoint = QUrl(url);
        config.model = QStringLiteral("tls-mock");
        config.apiKey = "mock-tls-key";
        Engine untrusted;
        QSignalSpy rejected(&untrusted, &Engine::finished);
        untrusted.analyze(fixture(), config);
        QTRY_COMPARE(rejected.size(), 1);
        QCOMPARE(resultAt(rejected).code, QStringLiteral("network"));
        QSslConfiguration::setDefaultConfiguration(trusted);
        Engine engine;
        QSignalSpy spy(&engine, &Engine::finished);
        engine.analyze(fixture(), config);
        QTRY_COMPARE(spy.size(), 1);
        QSslConfiguration::setDefaultConfiguration(saved);
        const auto result = resultAt(spy);
        QVERIFY2(result.status == Status::Success, qPrintable(result.code + ' ' + result.message));
    }
};

QTEST_GUILESS_MAIN(TestNative)
#include "tst_microbe_native.moc"

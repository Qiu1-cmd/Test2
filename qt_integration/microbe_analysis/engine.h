#ifndef MICROBE_ENGINE_H
#define MICROBE_ENGINE_H

#include "reporting.h"

#include <QHash>
#include <QObject>
#include <QSharedPointer>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

namespace Microbe {
struct AiConfig {
    QUrl endpoint;                 // Provider base URL or full /chat/completions URL.
    QString model;
    QByteArray apiKey;              // AI provider key, supplied by the instrument application.
    QString knowledgePath;         // Optional chunks.jsonl or a knowledge folder containing index/chunks.jsonl.
    QString additionalInstructions;
    int timeoutMs = 120000;        // Total deadline for both stages.
    bool requestJsonMode = true;   // Disable if provider only supports prompt-based JSON.
    bool allowLoopbackHttp = false; // Explicit local test mode.
};

enum class Status { Success, LocalOnly, Degraded, InvalidInput, Cancelled };

struct Result {
    QString requestId;
    QString sampleId;
    Status status = Status::InvalidInput;
    LocalResult local;
    QJsonArray speciesEvaluations;
    Report report;
    QString code;
    QString message;
    int httpStatus = 0;

    QJsonObject toJson() const;
};

class Engine final : public QObject {
    Q_OBJECT
public:
    explicit Engine(QObject *parent = nullptr);
    // Invoke on the engine's owning thread. Each request snapshots its parameters.
    QString analyze(const Sample &sample, const AiConfig &config = AiConfig());
    void cancel(const QString &requestId);

signals:
    void finished(const Microbe::Result &result);

private:
    struct Request;
    void start(const QString &id);
    void send(const QString &id);
    void onReply(const QString &id, QNetworkReply *reply);
    void finish(const QString &id, Status status, const QString &code = {}, const QString &message = {});

    QNetworkAccessManager *network_;
    QHash<QString, QSharedPointer<Request>> requests_;
};
}
Q_DECLARE_METATYPE(Microbe::Result)
#endif

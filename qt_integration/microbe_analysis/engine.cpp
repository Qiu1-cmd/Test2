#include "engine.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslSocket>
#include <QThread>
#include <QTimer>
#include <QUuid>

namespace Microbe {
namespace {
constexpr int MaxResponse = 1024 * 1024;

QString statusName(Status status)
{
    switch (status) {
    case Status::Success: return QStringLiteral("success");
    case Status::LocalOnly: return QStringLiteral("local_only");
    case Status::Degraded: return QStringLiteral("degraded");
    case Status::InvalidInput: return QStringLiteral("invalid_input");
    case Status::Cancelled: return QStringLiteral("cancelled");
    }
    return {};
}

QUrl completionUrl(const AiConfig &config)
{
    QUrl url = config.endpoint;
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return {};
    if (url.scheme() != QStringLiteral("https")) {
        const auto host = url.host();
        const bool local = host == QStringLiteral("localhost") || QHostAddress(host).isLoopback();
        if (url.scheme() != QStringLiteral("http") || !local || !config.allowLoopbackHttp) return {};
    }
    QString path = url.path();
    while (path.endsWith('/')) path.chop(1);
    if (!path.endsWith(QStringLiteral("/chat/completions"))) path += QStringLiteral("/chat/completions");
    url.setPath(path);
    return url;
}

QString modelContent(const QByteArray &bytes)
{
    const auto response = QJsonDocument::fromJson(bytes).object();
    const auto choices = response.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty()) return {};
    const auto first = choices.first().toObject();
    const auto reason = first.value(QStringLiteral("finish_reason")).toString();
    if (reason == QStringLiteral("length") || reason == QStringLiteral("content_filter")) return {};
    return first.value(QStringLiteral("message")).toObject().value(QStringLiteral("content")).toString();
}

bool validKey(const QByteArray &key)
{
    if (key.isEmpty() || key.size() > 4096) return false;
    for (const unsigned char ch : key)
        if (ch < 33 || ch > 126) return false;
    return true;
}
}

struct Engine::Request {
    Sample sample;
    AiConfig config;
    QUrl url;
    Result result;
    QStringList knowledge;
    QNetworkReply *reply = nullptr;
    QTimer *timer = nullptr;
    QByteArray body;
    bool secondStage = false;
    bool cancelled = false;
};

QJsonObject Result::toJson() const
{
    return {{QStringLiteral("id"), requestId}, {QStringLiteral("sample_id"), sampleId},
            {QStringLiteral("status"), statusName(status)}, {QStringLiteral("code"), code},
            {QStringLiteral("message"), message}, {QStringLiteral("http_status"), httpStatus},
            {QStringLiteral("metrics"), local.metrics}, {QStringLiteral("species"), local.species},
            {QStringLiteral("changes"), local.changes}, {QStringLiteral("trends"), local.trends},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(local.warnings)},
            {QStringLiteral("species_evaluations"), speciesEvaluations},
            {QStringLiteral("evaluation"), report.evaluation}, {QStringLiteral("guidance"), report.guidance},
            {QStringLiteral("report_text"), report.text()}};
}

Engine::Engine(QObject *parent) : QObject(parent), network_(new QNetworkAccessManager(this))
{
    qRegisterMetaType<Microbe::Result>();
}

QString Engine::analyze(const Sample &sample, const AiConfig &config)
{
    Q_ASSERT(thread() == QThread::currentThread());
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto request = QSharedPointer<Request>::create();
    request->sample = sample;
    request->config = config;
    request->config.apiKey = config.apiKey.trimmed();
    request->result.requestId = id;
    request->result.sampleId = sample.id;
    requests_.insert(id, request);
    QTimer::singleShot(0, this, [this, id] { start(id); });
    return id;
}

void Engine::cancel(const QString &id)
{
    Q_ASSERT(thread() == QThread::currentThread());
    const auto request = requests_.value(id);
    if (!request || request->cancelled) return;
    request->cancelled = true;
    if (request->timer) request->timer->stop();
    if (request->reply) request->reply->disconnect(this);
    // Queue delivery so even an immediate cancel is asynchronous.
    QTimer::singleShot(0, this, [this, id] { finish(id, Status::Cancelled, QStringLiteral("cancelled"), QStringLiteral("本次分析已取消")); });
}

void Engine::start(const QString &id)
{
    const auto request = requests_.value(id);
    if (!request || request->cancelled) return;
    QString error;
    if (!calculate(request->sample, &request->result.local, &error)) {
        finish(id, Status::InvalidInput, QStringLiteral("sample"), error);
        return;
    }
    if (request->config.apiKey.isEmpty() && request->config.endpoint.isEmpty() && request->config.model.isEmpty()) {
        finish(id, Status::LocalOnly, QStringLiteral("no_ai_config"), QStringLiteral("本地计算完成"));
        return;
    }
    const auto &config = request->config;
    request->url = completionUrl(config);
    if (!validKey(config.apiKey) || config.model.trimmed().isEmpty() || config.model.size() > 256 ||
        request->url.isEmpty() || config.timeoutMs <= 0 || config.additionalInstructions.size() > 4000) {
        finish(id, Status::Degraded, QStringLiteral("ai_config"), QStringLiteral("请检查 AI 服务地址、模型、Key 和超时配置"));
        return;
    }
    if (request->url.scheme() == QStringLiteral("https") && !QSslSocket::supportsSsl()) {
        finish(id, Status::Degraded, QStringLiteral("tls_unavailable"), QStringLiteral("当前 Qt 未加载 TLS 后端"));
        return;
    }
    QString knowledgeWarning;
    request->knowledge = relevantKnowledge(config.knowledgePath, request->result.local, &knowledgeWarning);
    if (!knowledgeWarning.isEmpty()) request->result.local.warnings.append(knowledgeWarning);
    request->timer = new QTimer(this);
    request->timer->setSingleShot(true);
    connect(request->timer, &QTimer::timeout, this, [this, id] {
        finish(id, Status::Degraded, QStringLiteral("timeout"), QStringLiteral("本次 AI 分析超过总时限"));
    });
    request->timer->start(config.timeoutMs);
    send(id);
}

void Engine::send(const QString &id)
{
    const auto state = requests_.value(id);
    if (!state) return;
    const auto &config = state->config;
    const auto &local = state->result.local;
    const QJsonArray *first = state->secondStage ? &state->result.speciesEvaluations : nullptr;
    const auto messages = analysisMessages(state->sample, local, state->knowledge, config.additionalInstructions, first);
    QJsonObject body{{QStringLiteral("model"), config.model.trimmed()}, {QStringLiteral("messages"), messages},
                      {QStringLiteral("stream"), false}};
    if (config.requestJsonMode)
        body.insert(QStringLiteral("response_format"), QJsonObject{{QStringLiteral("type"), QStringLiteral("json_object")}});
    QNetworkRequest request(state->url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setRawHeader("Authorization", "Bearer " + config.apiKey);
    request.setRawHeader("Accept", "application/json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    state->body.clear();
    QNetworkReply *reply = network_->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    state->reply = reply;
    connect(reply, &QNetworkReply::readyRead, this, [this, id, reply] {
        const auto active = requests_.value(id);
        if (!active || active->reply != reply) return;
        if (active->body.size() + reply->bytesAvailable() > MaxResponse) {
            finish(id, Status::Degraded, QStringLiteral("response_limit"), QStringLiteral("AI 响应超过大小限制"));
            return;
        }
        active->body += reply->readAll();
    });
    connect(reply, &QNetworkReply::finished, this, [this, id, reply] { onReply(id, reply); });
}

void Engine::onReply(const QString &id, QNetworkReply *reply)
{
    const auto state = requests_.value(id);
    if (!state || state->reply != reply) return;
    state->reply = nullptr;
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    state->result.httpStatus = status;
    if (status && (status < 200 || status >= 300)) {
        finish(id, Status::Degraded, QStringLiteral("http"), QStringLiteral("AI 接口返回 HTTP %1").arg(status));
        return;
    }
    if (reply->error() != QNetworkReply::NoError) {
        finish(id, Status::Degraded, QStringLiteral("network"), QStringLiteral("无法连接 AI 接口，请检查网络或证书"));
        return;
    }
    if (state->body.size() + reply->bytesAvailable() > MaxResponse) {
        finish(id, Status::Degraded, QStringLiteral("response_limit"), QStringLiteral("AI 响应超过大小限制"));
        return;
    }
    const auto content = modelContent(state->body + reply->readAll());
    if (!state->secondStage) {
        if (!parseSpeciesResponse(content, state->result.local, &state->result.speciesEvaluations)) {
            finish(id, Status::Degraded, QStringLiteral("species_format"), QStringLiteral("AI 逐物种评价格式或覆盖范围不合格"));
            return;
        }
        state->secondStage = true;
        send(id);
        return;
    }
    if (!parseReportResponse(content, &state->result.report)) {
        finish(id, Status::Degraded, QStringLiteral("report_format"), QStringLiteral("AI 综合报告不符合两段格式或字数要求"));
        return;
    }
    finish(id, Status::Success);
}

void Engine::finish(const QString &id, Status status, const QString &code, const QString &message)
{
    const auto request = requests_.take(id);
    if (!request) return;
    if (request->timer) {
        request->timer->stop();
        request->timer->deleteLater();
    }
    if (request->reply) {
        request->reply->disconnect(this);
        request->reply->abort();
        request->reply->deleteLater();
    }
    request->result.status = status;
    request->result.code = code;
    request->result.message = message;
    if (status == Status::LocalOnly || status == Status::Degraded)
        request->result.report = localReport(request->result.local);
    emit finished(request->result);
}
}

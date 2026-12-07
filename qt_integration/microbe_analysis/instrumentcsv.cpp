#include "instrumentcsv.h"
#include <QFile>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <cmath>
#include <limits>

namespace Microbe {
namespace {
bool readCsv(const QString &path, const QStringList &required, QList<QJsonObject> *records, QString *error) {
    if (error) error->clear();
    auto fail = [error](const QString &s) { if (error) *error = s; return false; };
    if (!records) return fail(QStringLiteral("输出记录指针为空"));
    records->clear();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return fail(file.errorString());
    if (file.size() > 32 * 1024 * 1024) return fail(QStringLiteral("CSV 超过 32 MiB"));
    QByteArray bytes = file.readAll();
    if (bytes.startsWith("\xef\xbb\xbf")) bytes.remove(0, 3);
    const QString text = QString::fromUtf8(bytes);
    if (text.toUtf8() != bytes) return fail(QStringLiteral("CSV 不是有效 UTF-8 编码"));
    QList<QStringList> rows;
    QStringList row;
    QString field;
    enum State { Start, Bare, Quoted, Closed } state = Start;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (state == Quoted) {
            if (ch == '"') {
                if (i + 1 < text.size() && text.at(i + 1) == '"') { field += '"'; ++i; }
                else state = Closed;
            } else field += ch;
            continue;
        }
        if (ch == ',' || ch == '\r' || ch == '\n') {
            row << field; field.clear(); state = Start;
            if (ch != ',') {
                if (!(row.size() == 1 && row.first().isEmpty())) rows << row;
                row.clear();
                if (ch == '\r' && i + 1 < text.size() && text.at(i + 1) == '\n') ++i;
            }
        } else if (ch == '"' && state == Start) state = Quoted;
        else if (state == Closed || ch == '"') return fail(QStringLiteral("CSV 引号格式错误"));
        else { field += ch; state = Bare; }
    }
    if (state == Quoted) return fail(QStringLiteral("CSV 引号未闭合"));
    if (!field.isEmpty() || !row.isEmpty() || state != Start) { row << field; rows << row; }
    if (rows.isEmpty()) return fail(QStringLiteral("CSV 为空"));
    const QStringList header = rows.takeFirst();
    QSet<QString> names;
    for (const QString &h : header) {
        if (h.isEmpty() || names.contains(h)) return fail(QStringLiteral("CSV 表头为空或重复"));
        names.insert(h);
    }
    for (const auto &name : required)
        if (!names.contains(name)) return fail(QStringLiteral("CSV 缺少必需列：") + name);
    QList<QJsonObject> parsed;
    for (int i = 0; i < rows.size(); ++i) {
        if (rows.at(i).size() != header.size()) return fail(QStringLiteral("CSV 第 %1 条记录列数不匹配").arg(i + 1));
        QJsonObject obj;
        for (int j = 0; j < header.size(); ++j) obj.insert(header.at(j), rows.at(i).at(j));
        parsed << obj;
    }
    *records = parsed;
    return true;
}

bool failWith(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

QStringList splitItems(const QString &line)
{
    static const QRegularExpression separators(QStringLiteral("[,，、;；]"));
    return line.split(separators, Qt::SkipEmptyParts);
}
}

bool readParallelCsv(const QString &path, QList<QJsonObject> *records, QString *error)
{
    return readCsv(path, {QStringLiteral("序号"), QStringLiteral("统计时间"), QStringLiteral("详情")}, records, error);
}

bool readMeasurementCounts(const QString &path, QMap<QString, qint64> *counts, QString *error)
{
    if (!counts) return failWith(error, QStringLiteral("输出计数参数为空"));
    counts->clear();
    QList<QJsonObject> records;
    if (!readCsv(path, {QStringLiteral("序号"), QStringLiteral("测试时间"), QStringLiteral("详情")}, &records, error))
        return false;
    static const QRegularExpression countPattern(QStringLiteral("^\\s*[^:：;；。]+[:：]\\s*([0-9]{1,12})\\s*个\\s*$"));
    QSet<QString> ids;
    for (const auto &record : records) {
        const auto id = record.value(QStringLiteral("序号")).toString().trimmed();
        if (id.isEmpty() || ids.contains(id)) return failWith(error, QStringLiteral("measureData 存在空或重复的序号"));
        ids.insert(id);
        QString line = record.value(QStringLiteral("详情")).toString().section('\n', 0, 0).trimmed();
        if (line.endsWith(QChar(0x3002))) line.chop(1);
        if (line == QStringLiteral("未检测到目标")) {
            counts->insert(id, 0);
            continue;
        }
        const auto items = splitItems(line);
        qint64 sum = 0;
        bool valid = !items.isEmpty();
        for (const auto &item : items) {
            const auto m = countPattern.match(item);
            if (!m.hasMatch()) {
                valid = false;
                break;
            }
            sum += m.captured(1).toLongLong();
        }
        if (valid) counts->insert(id, sum);
    }
    if (counts->isEmpty()) return failWith(error, QStringLiteral("measureData 没有可识别的原始个体计数"));
    return true;
}

bool sampleFromParallelRecord(const QJsonObject &record, const QMap<QString, qint64> &measurements,
                              Sample *out, QString *error, bool useInstrumentShannon)
{
    if (error) error->clear();
    if (!out) return failWith(error, QStringLiteral("输出样本参数为空"));
    *out = {};
    Sample sample;
    const auto id = record.value(QStringLiteral("序号"));
    sample.id = id.isDouble() ? QString::number(id.toDouble(), 'g', 16) : id.toString().trimmed();
    sample.sampleTime = record.value(QStringLiteral("统计时间")).toString().trimmed();
    const QString details = record.value(QStringLiteral("详情")).toString().trimmed();
    if (details.isEmpty() || details.size() > 100000 || details.startsWith(QStringLiteral("统计序号")))
        return failWith(error, QStringLiteral("详情为空、过长或属于旧版统计格式"));

    static const QRegularExpression speciesPattern(QStringLiteral("^\\s*([^:：=]+?)\\s*[:：=]\\s*(\\d+(?:\\.\\d+)?|\\.\\d+)\\s*$"));
    static const QRegularExpression unitPattern(QStringLiteral("浓度单位\\s*[(（]\\s*([^）)]+)[)）]"));
    QString concentrationLine = details.section('\n', 0, 0).trimmed();
    const auto unit = unitPattern.match(concentrationLine);
    if (unit.hasMatch()) {
        sample.unit = unit.captured(1).trimmed();
        concentrationLine = concentrationLine.left(unit.capturedStart()).trimmed();
    }
    if (concentrationLine.endsWith(QChar(0x3002))) concentrationLine.chop(1);
    for (const auto &item : splitItems(concentrationLine)) {
        const auto m = speciesPattern.match(item);
        if (!m.hasMatch() || sample.species.contains(m.captured(1)))
            return failWith(error, QStringLiteral("浓度格式不正确或物种重复：") + item.left(64));
        sample.species.insert(m.captured(1), m.captured(2).toDouble());
    }
    if (sample.species.isEmpty()) return failWith(error, QStringLiteral("详情没有物种浓度"));

    static const QRegularExpression countPattern(QStringLiteral("^(?:实测个体总数|检测个体总数)[ :：=]+([0-9]{1,15})\\s*个?\\s*[。.]?$"));
    static const QRegularExpression changePattern(QStringLiteral("^\\s*(.+?)\\s*([+-]?[0-9]+(?:\\.[0-9]+)?)\\s*[%％]\\s*$"));
    for (const auto &rawLine : details.split('\n')) {
        const QString line = rawLine.trimmed();
        auto count = countPattern.match(line);
        if (count.hasMatch()) {
            if (sample.measuredCount >= 0) return failWith(error, QStringLiteral("实测个体总数重复"));
            sample.measuredCount = count.captured(1).toLongLong();
        }
        if (!line.startsWith(QStringLiteral("较上次变化"))) continue;
        for (const auto &item : splitItems(line.mid(6))) {
            const auto change = changePattern.match(item);
            if (change.hasMatch() && sample.species.contains(change.captured(1).trimmed()))
                sample.percentChanges.insert(change.captured(1).trimmed(), change.captured(2).toDouble());
        }
    }

    if (sample.measuredCount < 0 && !measurements.isEmpty()) {
        const auto groups = splitItems(record.value(QStringLiteral("统计组别")).toString());
        QSet<QString> seen;
        qint64 sum = 0;
        bool complete = !groups.isEmpty();
        for (const auto &group : groups) {
            const auto key = group.trimmed();
            if (seen.contains(key) || !measurements.contains(key) || measurements.value(key) < 0 ||
                measurements.value(key) > std::numeric_limits<qint64>::max() - sum) {
                complete = false;
                break;
            }
            seen.insert(key);
            sum += measurements.value(key);
        }
        if (complete) sample.measuredCount = sum;
    }
    if (useInstrumentShannon) {
        const auto value = record.value(QStringLiteral("多样性指数"));
        bool ok = value.isDouble();
        const double h = ok ? value.toDouble() : value.toString().toDouble(&ok);
        if (ok && std::isfinite(h) && h >= 0) sample.instrumentMetrics.insert(QStringLiteral("shannon_h"), h);
    }
    *out = sample;
    return true;
}
}

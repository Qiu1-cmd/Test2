#include "analysis.h"

#include <QSet>
#include <algorithm>
#include <cmath>

namespace Microbe {
namespace {
const QString H = QStringLiteral("shannon_h");
const QString D = QStringLiteral("margalef_d");
const QString J = QStringLiteral("pielou_j");

bool reject(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

bool validSpecies(const QMap<QString, double> &species)
{
    if (species.size() > 200) return false;
    for (auto it = species.cbegin(); it != species.cend(); ++it) {
        if (it.key().isEmpty() || it.key().size() > 64 || it.key().trimmed() != it.key() ||
            it.key().contains('\n') || it.key().contains('\r') ||
            !std::isfinite(it.value()) || it.value() < 0) return false;
    }
    return true;
}

void describeMetric(QJsonObject &metrics, const QJsonObject &fromDevice, const QString &key,
                    const QJsonValue &calculated, const QString &basis)
{
    const bool provided = fromDevice.contains(key);
    const QJsonValue value = provided ? fromDevice.value(key) : calculated;
    metrics.insert(key, value);
    const QString level = value.isDouble() ? grade(key, value.toDouble()) : QString();
    metrics.insert(key + QStringLiteral("_grade"), level.isEmpty() ? QJsonValue() : QJsonValue(level));
    metrics.insert(key + QStringLiteral("_source"), provided ? QStringLiteral("instrument") : basis);
}

bool validOverrides(const QJsonObject &overrides, const QMap<QString, double> &species)
{
    for (const QString &key : {H, D, J}) {
        if (!overrides.contains(key)) continue;
        const auto v = overrides.value(key);
        if (v.isNull()) continue;
        if (!v.isDouble() || !std::isfinite(v.toDouble()) || v.toDouble() < 0 ||
            (key == J && v.toDouble() > 1)) return false;
    }
    for (const QString &key : {QStringLiteral("dominant"), QStringLiteral("absolute")}) {
        if (!overrides.contains(key)) continue;
        const auto list = overrides.value(key);
        if (!list.isArray()) return false;
        QSet<QString> seen;
        for (const auto &v : list.toArray()) {
            const auto name = v.toString();
            if (!v.isString() || species.value(name) <= 0 || seen.contains(name)) return false;
            seen.insert(name);
        }
    }
    return true;
}

void calculateChanges(const Sample &sample, LocalResult &result)
{
    QMap<QString, QJsonValue> changes;
    if (!sample.previousSpecies.isEmpty()) {
        for (auto it = sample.previousSpecies.cbegin(); it != sample.previousSpecies.cend(); ++it) {
            if (it.value() <= 0) continue;
            const double delta = (sample.species.value(it.key()) - it.value()) / it.value() * 100.0;
            if (std::isfinite(delta)) changes.insert(it.key(), delta);
        }
        for (auto it = sample.species.cbegin(); it != sample.species.cend(); ++it) {
            if (it.value() > 0 && sample.previousSpecies.value(it.key()) == 0)
                changes.insert(it.key(), QJsonValue());
        }
    }
    for (auto it = sample.percentChanges.cbegin(); it != sample.percentChanges.cend(); ++it)
        changes.insert(it.key(), it.value());

    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        QJsonObject change{{QStringLiteral("species"), it.key()}, {QStringLiteral("pct"), it.value()}};
        change.insert(QStringLiteral("source"), sample.percentChanges.contains(it.key())
                          ? QStringLiteral("instrument") : QStringLiteral("previous_sample"));
        if (it.value().isNull()) change.insert(QStringLiteral("note"), QStringLiteral("本次新检出"));
        result.changes.append(change);
    }

    for (const auto &name : {QStringLiteral("楯纤虫"), QStringLiteral("钟虫"), QStringLiteral("轮虫")}) {
        const auto pct = changes.value(name);
        if (!pct.isDouble()) continue;
        const auto value = pct.toDouble();
        const bool rotifer = name == QStringLiteral("轮虫");
        // Small floating tolerance applies only to the inclusive decrease boundary.
        const bool supplied = sample.percentChanges.contains(name);
        const bool hit = rotifer ? value > 300.0 && (supplied || value - 300.0 > 1e-10)
                                 : value <= (supplied ? -70.0 : -70.0 + 1e-10) && value >= -100.0;
        if (hit) result.trends.append(QJsonObject{
            {QStringLiteral("rule"), name + (rotifer ? QStringLiteral("变多") : QStringLiteral("急速变少"))},
            {QStringLiteral("pct"), value}
        });
    }
}
}

QString grade(const QString &indicator, double value)
{
    if (!std::isfinite(value) || value < 0) return {};
    const double *limits = nullptr;
    const double h[] = {1.0, 1.5, 3.0};
    const double d[] = {1.5, 2.5, 4.0};
    const double j[] = {0.4, 0.6, 0.8};
    if (indicator == H) limits = h;
    if (indicator == D) limits = d;
    if (indicator == J && value < 1) limits = j;
    if (!limits) return {};
    const QStringList labels{QStringLiteral("差"), QStringLiteral("中"), QStringLiteral("良"), QStringLiteral("优")};
    return labels.at(int(value >= limits[0]) + int(value >= limits[1]) + int(value >= limits[2]));
}

bool calculate(const Sample &sample, LocalResult *out, QString *error)
{
    if (error) error->clear();
    if (!out) return reject(error, QStringLiteral("输出参数为空"));
    *out = {};
    if (!validSpecies(sample.species) || !validSpecies(sample.previousSpecies) ||
        sample.unit.size() > 64 || sample.id.size() > 128 || sample.sampleTime.size() > 64)
        return reject(error, QStringLiteral("物种、浓度或样本元数据超出有效范围"));
    if (!validOverrides(sample.instrumentMetrics, sample.species))
        return reject(error, QStringLiteral("仪器传入的指标或优势种名单不合法"));
    if (sample.percentChanges.size() > 400) return reject(error, QStringLiteral("变化数据过多"));
    for (auto it = sample.percentChanges.cbegin(); it != sample.percentChanges.cend(); ++it) {
        if ((!sample.species.contains(it.key()) && !sample.previousSpecies.contains(it.key())) ||
            !std::isfinite(it.value()) || it.value() < -100)
            return reject(error, QStringLiteral("物种变化率不合法"));
    }

    double total = 0;
    QStringList names;
    for (auto it = sample.species.cbegin(); it != sample.species.cend(); ++it) {
        if (it.value() > 0) {
            total += it.value();
            names.append(it.key());
        }
    }
    if (!std::isfinite(total) || total <= 0) return reject(error, QStringLiteral("缺少有效物种浓度"));
    if (!sample.occurrenceFrequency.isEmpty()) {
        if (sample.occurrenceFrequency.size() != names.size())
            return reject(error, QStringLiteral("出现频率须覆盖全部检出物种"));
        for (const auto &name : names) {
            const double value = sample.occurrenceFrequency.value(name);
            if (!std::isfinite(value) || value <= 0 || value > 1)
                return reject(error, QStringLiteral("出现频率须为 (0, 1] 内的比例"));
        }
    }
    std::stable_sort(names.begin(), names.end(), [&](const QString &a, const QString &b) {
        return sample.species.value(a) > sample.species.value(b);
    });

    LocalResult result;
    double h = 0;
    QJsonArray dominant, absolute;
    const auto overrides = sample.instrumentMetrics;
    const auto dominantOverride = overrides.value(QStringLiteral("dominant")).toArray();
    const auto absoluteOverride = overrides.value(QStringLiteral("absolute")).toArray();
    for (const auto &name : names) {
        const double concentration = sample.species.value(name);
        const double fraction = concentration / total;
        const double frequency = sample.occurrenceFrequency.value(name, 1.0);
        const double y = fraction * frequency;
        if (fraction > 0) h -= fraction * std::log(fraction);
        const bool isDominant = overrides.contains(QStringLiteral("dominant"))
            ? dominantOverride.contains(QJsonValue(name)) : y >= 0.02;
        const bool isAbsolute = overrides.contains(QStringLiteral("absolute"))
            ? absoluteOverride.contains(QJsonValue(name)) : fraction >= 0.10;
        if (isDominant) dominant.append(name);
        if (isAbsolute) absolute.append(name);
        result.species.append(QJsonObject{
            {QStringLiteral("name"), name}, {QStringLiteral("concentration"), concentration},
            {QStringLiteral("relative"), fraction}, {QStringLiteral("frequency"), frequency},
            {QStringLiteral("dominance_index"), y}, {QStringLiteral("dominant"), isDominant},
            {QStringLiteral("absolute"), isAbsolute}
        });
    }
    const int s = names.size();
    const auto count = sample.measuredCount;
    const bool hasCount = count >= s && count > 1;
    const auto d = hasCount ? QJsonValue((s - 1) / std::log(double(count))) : QJsonValue();
    const auto hValue = overrides.value(H);
    const QJsonValue effectiveH = overrides.contains(H) ? hValue : QJsonValue(h);
    QJsonValue j;
    if (s > 1 && effectiveH.isDouble()) {
        const double value = effectiveH.toDouble() / std::log(double(s));
        if (value <= 1.0 + 1e-12) j = std::abs(value - 1.0) <= 1e-12 ? 1.0 : value;
    }
    result.metrics = {{QStringLiteral("species_count"), s}, {QStringLiteral("total"), total},
                      {QStringLiteral("individual_count"), count >= 0 ? QJsonValue(double(count)) : QJsonValue()},
                      {QStringLiteral("dominant"), dominant}, {QStringLiteral("absolute"), absolute}};
    const QString calculated = QStringLiteral("calculated");
    const QString unavailable = QStringLiteral("unavailable");
    describeMetric(result.metrics, overrides, H, QJsonValue(h), calculated);
    describeMetric(result.metrics, overrides, D, d, hasCount ? calculated : unavailable);
    describeMetric(result.metrics, overrides, J, j, j.isDouble() ? calculated : unavailable);
    if (!hasCount && !overrides.contains(D))
        result.warnings.append(QStringLiteral("缺少有效实测个体总数，D不可计算"));
    if (j.isNull() && !overrides.contains(J))
        result.warnings.append(QStringLiteral("有效物种数不足或H′超出本样本可推导J的范围"));
    calculateChanges(sample, result);
    *out = result;
    return true;
}
}

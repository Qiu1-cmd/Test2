#ifndef MICROBE_ANALYSIS_H
#define MICROBE_ANALYSIS_H

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QStringList>

namespace Microbe {

struct Sample {
    QString id;
    QString sampleTime;
    QString unit;
    QMap<QString, double> species;
    QMap<QString, double> occurrenceFrequency;  // Fraction in (0, 1]. Supply every detected species or leave empty.
    qint64 measuredCount = -1;                  // Raw individual count, -1 when unavailable.
    QMap<QString, double> previousSpecies;      // Same unit. Used when percentChanges has no entry.
    QMap<QString, double> percentChanges;        // Instrument comparison, in percentage points of relative change.
    QJsonObject instrumentMetrics;              // Optional shannon_h, margalef_d, pielou_j, dominant, absolute.
};

struct LocalResult {
    QJsonObject metrics;  // Raw numeric values, per-indicator source and grade. Missing values are JSON null.
    QJsonArray species;
    QJsonArray changes;
    QJsonArray trends;
    QStringList warnings;
};

// Pure local calculation. Does not use the network or persist sample data.
bool calculate(const Sample &sample, LocalResult *out, QString *error = nullptr);
QString grade(const QString &indicator, double value);

}
#endif

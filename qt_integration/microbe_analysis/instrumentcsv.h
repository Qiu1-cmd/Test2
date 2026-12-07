#ifndef MICROBE_INSTRUMENTCSV_H
#define MICROBE_INSTRUMENTCSV_H

#include "analysis.h"

namespace Microbe {
bool readParallelCsv(const QString &path, QList<QJsonObject> *records, QString *error = nullptr);
bool readMeasurementCounts(const QString &path, QMap<QString, qint64> *counts, QString *error = nullptr);

// A missing measurement group leaves measuredCount unavailable. The instrument can supply it directly.
bool sampleFromParallelRecord(const QJsonObject &record, const QMap<QString, qint64> &measurements,
                              Sample *out, QString *error = nullptr, bool useInstrumentShannon = false);
}
#endif

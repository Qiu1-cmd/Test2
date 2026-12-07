#ifndef MICROBE_REPORTING_H
#define MICROBE_REPORTING_H

#include "analysis.h"

namespace Microbe {
struct Report {
    QString evaluation;
    QString guidance;
    QString text() const;
};

// Pure functions shared by instrument and tests. The model receives evidence as JSON data.
QJsonArray analysisMessages(const Sample &sample, const LocalResult &local, const QStringList &knowledge,
                            const QString &additionalInstructions, const QJsonArray *speciesEvaluations = nullptr);
bool parseSpeciesResponse(const QString &content, const LocalResult &local, QJsonArray *out);
bool parseReportResponse(const QString &content, Report *out);
Report localReport(const LocalResult &local);
QStringList relevantKnowledge(const QString &path, const LocalResult &local, QString *warning);
}
#endif

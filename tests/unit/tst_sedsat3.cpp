// SedSAT3 – Sediment Source Assessment Tool, version 3
// U.S. Geological Survey. See LICENSE.md and DISCLAIMER.md in the repository root.

// Unit tests for the defects found in the USGS code review (October 2026) and
// for the reproducibility of the MCMC. Run with the unit-test build:
//
//   qmake tests/unit/unittests.pro && make && ./sedsat3-unittests
//
// Each test names the review item it covers; docs/review/REVIEW_RESPONSE.md
// lists them.

#include <QtTest>
#include <QApplication>
#include <QCheckBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QDir>

#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include <tuple>

#include "analysishost.h"
#include "progressreporter.h"
#include "conductor.h"
#include "sourcesinkdata.h"
#include "concentrationset.h"
#include "cmbdistribution.h"
#include "contribution.h"
#include "resultitem.h"
#include "numericparsing.h"
#include "randomstream.h"
#include "MCMC.h"
#include "testmcmc.h"
#include "Binary.h"
#include "elementstablemodel.h"
#include "elementtabledelegate.h"
#include <QMouseEvent>
#include <QStyleOptionViewItem>
#include "formelementinformation.h"
#include "mcmcdiagnostics.h"
#include "randomstream.h"
#include "targetsheet.h"
#ifdef SEDSAT3_TEST_EXCEL
#include "excelimport.h"
#include "xlsxdocument.h"
#endif

namespace {

/// AnalysisHost that records warnings instead of showing them
class RecordingHost : public AnalysisHost
{
public:
    void ShowWarning(const std::string& message) override { warnings.push_back(message); }
    ProgressReporter* CreateProgressReporter(int, bool) override { return new NullProgressReporter(); }
    void DisposeProgressReporter(ProgressReporter* reporter) override { delete reporter; }

    bool Warned(const std::string& text) const
    {
        for (const std::string& warning : warnings)
            if (warning.find(text) != std::string::npos)
                return true;
        return false;
    }

    std::vector<std::string> warnings;
};

/// group -> sample -> constituent -> value
using GroupData = std::map<std::string, std::map<std::string, std::map<std::string, double>>>;

/// Builds a dataset the way the importers do
void BuildData(SourceSinkData& data, const GroupData& groups, const std::string& target)
{
    for (const auto& [group, samples] : groups)
    {
        Elemental_Profile_Set* set = data.AppendSampleSet(group);
        for (const auto& [sample, values] : samples)
        {
            Elemental_Profile profile;
            for (const auto& [constituent, value] : values)
                profile.AppendElement(constituent, value);
            set->AppendProfile(sample, profile);
        }
    }
    data.SetTargetGroup(target);
    data.PopulateElementInformation();
    data.PopulateElementDistributions();
    data.AssignAllDistributions();
}

/// Two sources and a target, all values positive
GroupData PositiveGroups()
{
    return {
        {"Agriculture", {{"A1", {{"Al", 8.1}, {"Fe", 4.0}}}, {"A2", {{"Al", 7.6}, {"Fe", 4.4}}},
                         {"A3", {{"Al", 8.9}, {"Fe", 3.7}}}, {"A4", {{"Al", 8.4}, {"Fe", 4.1}}}}},
        {"Forest", {{"F1", {{"Al", 5.2}, {"Fe", 2.9}}}, {"F2", {{"Al", 5.9}, {"Fe", 3.1}}},
                    {"F3", {{"Al", 4.8}, {"Fe", 2.6}}}, {"F4", {{"Al", 5.5}, {"Fe", 3.3}}}}},
        {"Mixture", {{"M1", {{"Al", 6.8}, {"Fe", 3.5}}}}},
    };
}

QJsonObject ResultsJson(Conductor& conductor)
{
    Results* results = conductor.GetResults();
    QJsonObject json = results->toJsonObject();
    delete results;
    return json;
}

} // namespace

class SedSAT3Tests : public QObject
{
    Q_OBJECT

private slots:
    // ---------- Numeric parser (review: NaN handling; Phase 4) ----------
    void parser_acceptsNumbers_data();
    void parser_acceptsNumbers();
    void parser_rejects_data();
    void parser_rejects();
    void parser_variantAndJson();

    // ---------- Box-Cox (review item 2.6) ----------
    void boxcox_positiveData();
    void boxcox_zeroAndNegativeData();
    void boxcox_lambdaZeroAndNearZero();
    void boxcox_logLikelihoodIsFinite();

    // ---------- CBinary::operator[] (review item 2.4) ----------
    void binary_indexing();

    // ---------- CheckNegativeElements (review item 2.3) ----------
    void negativeCheck_clean();
    void negativeCheck_negative();
    void negativeCheck_sourceAfterTarget();

    // ---------- "Include all elements" (review item 2.2 / G1) ----------
    void includeAll_dataLevel();
    void includeAll_checkBox();
    void includeColumn_singleClickToggles();
    void notesColumn_editedAndSaved();

    // ---------- Distribution fitting (review item 2.1 / B1) ----------
    void distributionFitting_degenerateSets();
    void distributionFitting_conductor();

    // ---------- Random numbers and MCMC (review: RNG seed, thread safety) ----------
    void random_streamsAreReproducible();
    void random_seedParsing();
    void mcmc_sameSeedSameResult();
    void mcmc_differentSeedDifferentResult();
    void mcmc_independentOfThreadCount();

    // ---------- Follow-up to the review's supplementary documents ----------
    void levenbergMarquardt_contributionsSumToOne();
    void levenbergMarquardt_singleSampleSource();
    void errorAnalysis_sameSeedSameResult();
    void negativeContribution_warned();
    void distribution_uniformCurveIsFinite();
    void interface_copiesKeepNotes();

    // Domain review (L. Gorman Sanisaca, October 2026)
    void fingerprinting_isotopeBaseElementExcluded();
    void fingerprinting_organicCarbonAsIsotopeBase();
    void omSizeCorrection_isotopesNotCorrectedByDefault();
    void dfaConfusionMatrix();
    void mcmcDiagnostics();
    void mcmc_correlatedProposalReproducible();
    void mcmc_resultsHaveConvergenceDiagnostics();
    void excludedTargetSample();
    void multiwayDiscriminantPower_runs();
    void correlationMatrix_correctedWithSelectedElements();
    void bracketTest_tolerance();

    // ---------- Excel import (reviewer test plan, Tests 4a and 4b) ----------
    void excelImport();
    void targetSheetGuess();
};

// =====================================================================
// Bracket test tolerance (domain review: Sed_SAT 1.0 had one)
// =====================================================================

void SedSAT3Tests::bracketTest_tolerance()
{
    // Sources: Al 4.8-8.9 (range 4.1), Fe 2.6-4.4 (range 1.8). The target
    // is 0.6 above the Al maximum (14.6% of the range) and 0.2 below the Fe
    // minimum (11.1%).
    GroupData groups = PositiveGroups();
    groups["Mixture"]["M1"] = {{"Al", 9.5}, {"Fe", 2.4}};
    SourceSinkData data;
    BuildData(data, groups, "Mixture");

    const CMBVector none = data.BracketTest(std::string("M1"), false);
    QCOMPARE(none.valueAt(0), 1.0);
    QCOMPARE(none.valueAt(1), 1.0);
    const CMBVector ten = data.BracketTest(std::string("M1"), false, 0.10);
    QCOMPARE(ten.valueAt(0), 1.0);
    QCOMPARE(ten.valueAt(1), 1.0);
    const CMBVector twelve = data.BracketTest(std::string("M1"), false, 0.12);
    QCOMPARE(twelve.valueAt(0), 1.0);   // Al still outside
    QCOMPARE(twelve.valueAt(1), 0.0);   // Fe inside
    const CMBVector fifteen = data.BracketTest(std::string("M1"), false, 0.15);
    QCOMPARE(fifteen.valueAt(0), 0.0);
    QCOMPARE(fifteen.valueAt(1), 0.0);

    const CMBMatrix batch = data.BracketTest(false, false, false, 0.15);
    QCOMPARE(batch[0][0], 0.0);
    QCOMPARE(batch[1][0], 0.0);

    // Through the tool: blank is 0, a negative or non-numeric value is refused
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    std::map<std::string, std::string> args = {{"Use only selected elements", "false"}, {"Use only selected samples", "false"},
                                               {"Correct based on size and organic matter", "false"}, {"Sample", "M1"}};
    QVERIFY(conductor.Execute("Bracketing Analysis", args));
    args["Tolerance (%)"] = "15";
    QVERIFY(conductor.Execute("Bracketing Analysis", args));
    QVERIFY(conductor.Execute("Bracketing Analysis Batch", args));
    args["Tolerance (%)"] = "-5";
    QVERIFY(!conductor.Execute("Bracketing Analysis", args));
    QVERIFY(host.Warned("tolerance"));
    args["Tolerance (%)"] = "ten";
    QVERIFY(!conductor.Execute("Bracketing Analysis Batch", args));
}

// =====================================================================
// Numeric parser
// =====================================================================

void SedSAT3Tests::parser_acceptsNumbers_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<double>("expected");
    QTest::newRow("integer") << "12" << 12.0;
    QTest::newRow("negative decimal") << "-0.5" << -0.5;
    QTest::newRow("plus sign") << "+3" << 3.0;
    QTest::newRow("exponent") << "1.5e-3" << 1.5e-3;
    QTest::newRow("upper-case exponent") << "2E+02" << 200.0;
    QTest::newRow("leading point") << ".25" << 0.25;
    QTest::newRow("trailing point") << "5." << 5.0;
    QTest::newRow("surrounding spaces") << "  42.0  " << 42.0;
}

void SedSAT3Tests::parser_acceptsNumbers()
{
    QFETCH(QString, text);
    QFETCH(double, expected);
    double value = -1;
    QString error;
    QVERIFY2(parseNumericCell(text, value, error), qPrintable(error));
    QCOMPARE(value, expected);
}

void SedSAT3Tests::parser_rejects_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("reason");
    QTest::newRow("empty") << "" << "empty";
    QTest::newRow("blank") << "   " << "empty";
    QTest::newRow("NaN") << "NaN" << "not a finite number";
    QTest::newRow("nan") << "nan" << "not a finite number";
    QTest::newRow("inf") << "inf" << "not a finite number";
    QTest::newRow("-inf") << "-inf" << "not a finite number";
    QTest::newRow("Infinity") << "Infinity" << "not a finite number";
    QTest::newRow("text") << "abc" << "not a number";
    QTest::newRow("embedded NaN") << "31NaN50" << "not a number";
    QTest::newRow("decimal comma") << "1,5" << "decimal separator";
    QTest::newRow("thousands separator") << "1,234" << "decimal separator";
    QTest::newRow("two numbers") << "1 2" << "not a number";
    QTest::newRow("overflow") << "1e400" << "too large";
    QTest::newRow("hexadecimal") << "0x10" << "not a number";
}

void SedSAT3Tests::parser_rejects()
{
    QFETCH(QString, text);
    QFETCH(QString, reason);
    double value = 7.0;
    QString error;
    QVERIFY(!parseNumericCell(text, value, error));
    QCOMPARE(value, 7.0);  // unchanged on failure
    QVERIFY2(error.contains(reason), qPrintable(error));
}

void SedSAT3Tests::parser_variantAndJson()
{
    double value = 0;
    QString error;

    // Spreadsheet cells
    QVERIFY(parseNumericValue(QVariant(3.25), value, error));
    QCOMPARE(value, 3.25);
    QVERIFY(parseNumericValue(QVariant(7), value, error));
    QCOMPARE(value, 7.0);
    QVERIFY(parseNumericValue(QVariant(QStringLiteral("8.5")), value, error));
    QCOMPARE(value, 8.5);
    QVERIFY(!parseNumericValue(QVariant(std::numeric_limits<double>::quiet_NaN()), value, error));
    QVERIFY(!parseNumericValue(QVariant(std::numeric_limits<double>::infinity()), value, error));
    QVERIFY(!parseNumericValue(QVariant(QStringLiteral("NaN")), value, error));
    QVERIFY(!parseNumericValue(QVariant(), value, error));
    QVERIFY(!parseNumericValue(QVariant(true), value, error));

    // Project-file values
    QVERIFY(parseNumericJson(QJsonValue(2.5), value, error));
    QCOMPARE(value, 2.5);
    QVERIFY(parseNumericJson(QJsonValue(QStringLiteral("4")), value, error));
    QVERIFY(!parseNumericJson(QJsonValue(QJsonValue::Null), value, error));
    QVERIFY(!parseNumericJson(QJsonValue(QJsonValue::Undefined), value, error));
    QVERIFY(!parseNumericJson(QJsonValue(true), value, error));

    // A NaN saved to a project file comes back as null and is refused
    QJsonObject saved;
    saved["Al"] = std::numeric_limits<double>::quiet_NaN();
    const QJsonObject reloaded = QJsonDocument::fromJson(QJsonDocument(saved).toJson()).object();
    QVERIFY(!parseNumericJson(reloaded["Al"], value, error));

    QVERIFY(AllFinite({1.0, 2.0}));
    QVERIFY(!AllFinite({1.0, std::numeric_limits<double>::quiet_NaN()}));
}

// =====================================================================
// Box-Cox
// =====================================================================

void SedSAT3Tests::boxcox_positiveData()
{
    ConcentrationSet data;
    for (double x : {1.0, 2.0, 4.0, 8.0, 16.0})
        data.push_back(x);
    QVERIFY(data.CanBoxCoxTransform());

    const ConcentrationSet half = data.ApplyBoxCoxTransform(0.5, false);
    for (size_t i = 0; i < data.size(); i++)
        QCOMPARE(half[i], (std::sqrt(data[i]) - 1.0) / 0.5);

    const ConcentrationSet one = data.ApplyBoxCoxTransform(1.0, false);
    for (size_t i = 0; i < data.size(); i++)
        QCOMPARE(one[i], data[i] - 1.0);

    const double lambda = data.FindOptimalBoxCoxParameter(-5.0, 5.0, 10);
    QVERIFY(std::isfinite(lambda));
    QVERIFY(lambda >= -5.0 && lambda <= 5.0);
}

void SedSAT3Tests::boxcox_zeroAndNegativeData()
{
    for (double bad : {0.0, -1.5})
    {
        ConcentrationSet data;
        for (double x : {2.0, 3.0, bad, 5.0})
            data.push_back(x);
        QVERIFY(!data.CanBoxCoxTransform());

        // Left untransformed, never log(0) or a NaN
        const ConcentrationSet transformed = data.ApplyBoxCoxTransform(0.0, false);
        for (size_t i = 0; i < data.size(); i++)
            QCOMPARE(transformed[i], data[i]);
        QCOMPARE(data.FindOptimalBoxCoxParameter(-5.0, 5.0, 10), 1.0);
    }
}

void SedSAT3Tests::boxcox_lambdaZeroAndNearZero()
{
    for (double x : {0.01, 0.5, 1.0, 3.0, 250.0})
    {
        QCOMPARE(ConcentrationSet::BoxCoxTransformValue(x, 0.0), std::log(x));

        // Near zero the transform tends to log x; the difference is about
        // lambda (log x)^2 / 2, so it must be that small and computed without
        // the cancellation of (x^lambda - 1)
        for (double lambda : {1e-12, -1e-9, 1e-6, -1e-4})
        {
            const double value = ConcentrationSet::BoxCoxTransformValue(x, lambda);
            const double log_x = std::log(x);
            const double expected = log_x + lambda * log_x * log_x / 2.0;
            QVERIFY2(std::fabs(value - expected) <= 1e-12 * std::max(1.0, std::fabs(log_x)) +
                                                      std::fabs(lambda * lambda * log_x * log_x * log_x),
                     qPrintable(QString("x=%1 lambda=%2 value=%3 expected=%4")
                                    .arg(x).arg(lambda).arg(value, 0, 'g', 17).arg(expected, 0, 'g', 17)));
        }

        // Away from zero the textbook formula is used unchanged
        QCOMPARE(ConcentrationSet::BoxCoxTransformValue(x, -0.8), (std::pow(x, -0.8) - 1.0) / -0.8);
    }
}

void SedSAT3Tests::boxcox_logLikelihoodIsFinite()
{
    ConcentrationSet data;
    for (double x : {1.2, 2.5, 3.1, 4.8, 7.7})
        data.push_back(x);
    QVERIFY(std::isfinite(data.CalculateBoxCoxLogLikelihood(0.5)));

    data.push_back(0.0);
    QVERIFY(std::isnan(data.CalculateBoxCoxLogLikelihood(0.5)));
}

// =====================================================================
// CBinary
// =====================================================================

void SedSAT3Tests::binary_indexing()
{
    CBinary binary(4);
    binary[0] = 1;
    binary[3] = 1;
    QCOMPARE(binary[0], 1);
    QCOMPARE(binary[1], 0);
    QCOMPARE(binary[3], 1);

    bool threw = false;
    try { binary[4] = 1; }
    catch (const std::out_of_range&) { threw = true; }
    QVERIFY(threw);

    // No digits at all: the old code dereferenced a null pointer here
    CBinary empty;
    threw = false;
    try { (void)empty[0]; }
    catch (const std::out_of_range&) { threw = true; }
    QVERIFY(threw);
}

// =====================================================================
// CheckNegativeElements
// =====================================================================

void SedSAT3Tests::negativeCheck_clean()
{
    SourceSinkData data;
    BuildData(data, PositiveGroups(), "Mixture");
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    QVERIFY(conductor.CheckNegativeElements(&data));
    QVERIFY(host.warnings.empty());

    std::map<std::string, std::vector<std::string>> none = {{"M1", {}}};
    QVERIFY(conductor.CheckNegativeElements(none));
}

void SedSAT3Tests::negativeCheck_negative()
{
    GroupData groups = PositiveGroups();
    groups["Forest"]["F2"]["Fe"] = -0.1;
    SourceSinkData data;
    BuildData(data, groups, "Mixture");
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    QVERIFY(!conductor.CheckNegativeElements(&data));
    QVERIFY(host.Warned("'Fe'"));
    QVERIFY(host.Warned("'Forest'"));

    std::map<std::string, std::vector<std::string>> some = {{"M1", {"Fe"}}};
    QVERIFY(!conductor.CheckNegativeElements(some));
}

void SedSAT3Tests::negativeCheck_sourceAfterTarget()
{
    // "Pasture" sorts after the target "Mixture"; the check used to skip
    // the last group alphabetically and so missed it
    GroupData groups = PositiveGroups();
    groups["Pasture"] = {{"P1", {{"Al", 6.0}, {"Fe", 0.0}}}, {"P2", {{"Al", 6.4}, {"Fe", 3.0}}}};
    SourceSinkData data;
    BuildData(data, groups, "Mixture");
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    QVERIFY(!conductor.CheckNegativeElements(&data));
    QVERIFY(host.Warned("'Pasture'"));
}

// =====================================================================
// Include all elements
// =====================================================================

void SedSAT3Tests::includeAll_dataLevel()
{
    SourceSinkData data;
    BuildData(data, PositiveGroups(), "Mixture");
    data.IncludeExcludeAllElements(false);
    for (const auto& element : *data.GetElementInformation())
        QVERIFY(!element.second.include_in_analysis);
    data.IncludeExcludeAllElements(true);
    for (const auto& element : *data.GetElementInformation())
        QVERIFY(element.second.include_in_analysis);
}

void SedSAT3Tests::includeAll_checkBox()
{
    SourceSinkData data;
    BuildData(data, PositiveGroups(), "Mixture");

    FormElementInformation form;
    ElementTableModel model(&data);
    form.setModel(&model);
    QCheckBox* check_box = form.findChild<QCheckBox*>("Include_Exclude_All_checkBox");
    QVERIFY(check_box != nullptr);

    // The label never changes, and the box shows the data's state
    QCOMPARE(check_box->text(), QStringLiteral("Include all elements"));
    QVERIFY(check_box->isChecked());

    // Unchecking excludes every element; checking includes every element
    check_box->setChecked(false);
    for (const auto& element : *data.GetElementInformation())
        QVERIFY(!element.second.include_in_analysis);
    QCOMPARE(check_box->text(), QStringLiteral("Include all elements"));

    check_box->setChecked(true);
    for (const auto& element : *data.GetElementInformation())
        QVERIFY(element.second.include_in_analysis);

    // Excluding one element in the table clears the box without excluding the rest
    model.setData(model.index(0, 4), false, Qt::EditRole);  // what the table's check box sends
    QVERIFY(!check_box->isChecked());
    model.setData(model.index(0, 4), true, Qt::EditRole);
    QVERIFY(check_box->isChecked());
    model.setData(model.index(0, 4), QStringLiteral("No"), Qt::EditRole);  // text also works
    QVERIFY(!check_box->isChecked());
    int included = 0;
    for (const auto& element : *data.GetElementInformation())
        included += element.second.include_in_analysis ? 1 : 0;
    QCOMPARE(included, int(data.GetElementInformation()->size()) - 1);
}

void SedSAT3Tests::notesColumn_editedAndSaved()
{
    // Domain review: a free-text notes column in Constituent Properties
    SourceSinkData data;
    BuildData(data, PositiveGroups(), "Mixture");
    ElementTableModel model(&data);
    QCOMPARE(model.columnCount(), 6);
    QCOMPARE(model.headerData(5, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("Notes"));
    QVERIFY(model.flags(model.index(0, 5)) & Qt::ItemIsEditable);

    const std::string element = data.GetElementNames()[0];
    const QString note = QStringLiteral("Excluded: below detection in most sources");
    QVERIFY(model.setData(model.index(0, 5), note, Qt::EditRole));
    QCOMPARE(QString::fromStdString(data.GetElementInformation(element)->notes), note);
    QCOMPARE(model.data(model.index(0, 5)).toString(), note);

    // Saved with the project, and older projects without notes still load
    QJsonObject json = data.ElementInformationToJsonObject();
    QCOMPARE(json[QString::fromStdString(element)].toObject()["Notes"].toString(), note);
    SourceSinkData reloaded;
    QVERIFY(reloaded.ReadElementInformationfromJsonObject(json));
    QCOMPARE(QString::fromStdString(reloaded.GetElementInformation(element)->notes), note);

    QJsonObject old_entry = json[QString::fromStdString(element)].toObject();
    old_entry.remove("Notes");
    json[QString::fromStdString(element)] = old_entry;
    QVERIFY(reloaded.ReadElementInformationfromJsonObject(json));
    QVERIFY(reloaded.GetElementInformation(element)->notes.empty());
    QVERIFY(reloaded.GetElementInformation(element)->include_in_analysis);
}

void SedSAT3Tests::includeColumn_singleClickToggles()
{
    // Test results G3: one click on "Include in analysis" toggles it
    SourceSinkData data;
    BuildData(data, PositiveGroups(), "Mixture");
    ElementTableModel model(&data);
    ElementTableDelegate delegate(&data, nullptr);
    const QModelIndex cell = model.index(0, 4);
    const std::string element = data.GetElementNames()[0];
    QVERIFY(data.GetElementInformation(element)->include_in_analysis);

    QMouseEvent click(QEvent::MouseButtonRelease, QPointF(5, 5), QPointF(5, 5),
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QStyleOptionViewItem option;
    QVERIFY(delegate.editorEvent(&click, &model, option, cell));
    QVERIFY(!data.GetElementInformation(element)->include_in_analysis);
    QCOMPARE(model.data(cell).toString(), QStringLiteral("No"));
    QVERIFY(delegate.editorEvent(&click, &model, option, cell));
    QVERIFY(data.GetElementInformation(element)->include_in_analysis);
    QVERIFY(delegate.createEditor(nullptr, option, cell) == nullptr);  // no editor to click through
}

// =====================================================================
// Distribution fitting
// =====================================================================

void SedSAT3Tests::distributionFitting_degenerateSets()
{
    // Empty, single and constant sets used to loop forever (zero step) or
    // index series that did not exist; they must return promptly
    std::vector<std::vector<double>> sets = {{}, {3.0}, {2.0, 2.0, 2.0}};
    for (const auto& values : sets)
    {
        ConcentrationSet data;
        for (double x : values)
            data.push_back(x);
        QVERIFY(!data.CanFitDistribution());
        const CMBTimeSeriesSet pdf = data.CreateFittedDistribution(distribution_type::normal);
        QVERIFY(pdf.Contains("Observed"));
        QVERIFY(!pdf.Contains("Fitted"));
        const CMBTimeSeriesSet cdf = data.CreateCDFComparison(distribution_type::lognormal);
        QVERIFY(!cdf.Contains("Fitted"));
        QVERIFY(std::isnan(data.CalculateKolmogorovSmirnovStatistic(distribution_type::normal)));
    }

    // A proper set gives named, non-empty series
    ConcentrationSet data;
    for (double x : {1.0, 2.0, 2.5, 3.5, 5.0})
        data.push_back(x);
    const CMBTimeSeriesSet pdf = data.CreateFittedDistribution(distribution_type::lognormal);
    QVERIFY(pdf.Contains("Observed"));
    QVERIFY(pdf.Contains("Fitted"));
    QCOMPARE(int(pdf["Observed"].size()), 5);
    QVERIFY(pdf["Fitted"].size() > 10);
}

void SedSAT3Tests::distributionFitting_conductor()
{
    std::map<std::string, std::string> arguments = {
        {"Constituent", "Al"},
        {"Source/Target group", "Agriculture"},
        {"Box-cox transformation", "false"},
        {"OM and Size Correct based on target sample", ""},
        {"Use only selected samples", "false"},
    };

    // Normal case: both fitted distributions, no exception
    {
        SourceSinkData data;
        BuildData(data, PositiveGroups(), "Mixture");
        RecordingHost host;
        Conductor conductor(&host);
        conductor.SetData(&data);
        QVERIFY(conductor.Execute("DF", arguments));
        const QJsonObject results = ResultsJson(conductor);
        QCOMPARE(results.size() >= 2, true);
    }

    // A group with one sample: refused with a message, not a crash
    {
        GroupData groups = PositiveGroups();
        groups["Agriculture"] = {{"A1", {{"Al", 8.1}, {"Fe", 4.0}}}};
        SourceSinkData data;
        BuildData(data, groups, "Mixture");
        RecordingHost host;
        Conductor conductor(&host);
        conductor.SetData(&data);
        QVERIFY(!conductor.Execute("DF", arguments));
        QVERIFY(host.Warned("at least two samples"));
    }

    // An unknown constituent: refused with a message
    {
        SourceSinkData data;
        BuildData(data, PositiveGroups(), "Mixture");
        RecordingHost host;
        Conductor conductor(&host);
        conductor.SetData(&data);
        std::map<std::string, std::string> unknown = arguments;
        unknown["Constituent"] = "Zr";
        QVERIFY(!conductor.Execute("DF", unknown));
        QVERIFY(host.Warned("'Zr'"));
    }
}

// =====================================================================
// Random numbers and MCMC
// =====================================================================

void SedSAT3Tests::random_streamsAreReproducible()
{
    RandomStream a(42, 0), b(42, 0), other_stream(42, 1), other_seed(43, 0);
    bool differs_by_stream = false, differs_by_seed = false;
    for (int i = 0; i < 1000; i++)
    {
        const double x = a.Uniform();
        QCOMPARE(x, b.Uniform());
        QVERIFY(x >= 0.0 && x < 1.0);
        differs_by_stream |= (x != other_stream.Uniform());
        differs_by_seed |= (x != other_seed.Uniform());
        const double n = a.StandardNormal();
        QCOMPARE(n, b.StandardNormal());
        QVERIFY(std::isfinite(n));
    }
    QVERIFY(differs_by_stream);
    QVERIFY(differs_by_seed);

    // The values are fixed by the C++ standard's mt19937_64 and seed_seq and
    // this file's transforms, so they are the same on every platform
    RandomStream fixed(20261016, 0);
    const double first = fixed.Uniform();
    RandomStream again(20261016, 0);
    QCOMPARE(again.Uniform(), first);
}

void SedSAT3Tests::random_seedParsing()
{
    std::uint64_t seed = 0;
    QVERIFY(ParseRandomSeed("42", seed));
    QCOMPARE(seed, std::uint64_t(42));
    QVERIFY(ParseRandomSeed(" 18446744073709551615 ", seed));
    QCOMPARE(seed, std::uint64_t(18446744073709551615ULL));
    QVERIFY(ParseRandomSeed("", seed));      // drawn
    QVERIFY(!ParseRandomSeed("-1", seed));
    QVERIFY(!ParseRandomSeed("1.5", seed));
    QVERIFY(!ParseRandomSeed("abc", seed));
    QVERIFY(!ParseRandomSeed("18446744073709551616", seed));  // 2^64
}

namespace {

/// Runs the test MCMC (the "Test CMB Bayesian" model) and returns its samples
std::vector<std::vector<double>> RunTestMCMC(std::uint64_t seed, int threads, const QString& folder,
                                             int samples_count = 800, int burnin = 100)
{
    CMCMC<TestMCMC> mcmc;
    TestMCMC model;
    mcmc.Model = &model;
    model.InitializeParametersObservations({0.1, 1.0}, {1.0, 10.0});
    mcmc.SetProperty("number_of_samples", std::to_string(samples_count));
    mcmc.SetProperty("number_of_chains", "8");
    mcmc.SetProperty("number_of_burnout_samples", std::to_string(burnin));
    mcmc.SetProperty("number_of_threads", std::to_string(threads));
    mcmc.SetRandomSeed(seed);

    CMBTimeSeriesSet samples;
    mcmc.initialize(&samples, true);
    NullProgressReporter progress;
    mcmc.step(8, samples_count, (folder + "/samples.txt").toStdString(), &samples, &progress);

    std::vector<std::vector<double>> values;
    for (size_t series = 0; series < samples.size(); series++)
    {
        std::vector<double> column;
        for (size_t i = 0; i < samples[series].size(); i++)
            column.push_back(samples[series].getValue(i));
        values.push_back(column);
    }
    return values;
}

} // namespace

void SedSAT3Tests::mcmc_sameSeedSameResult()
{
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    const auto first = RunTestMCMC(42, 4, folder.path());
    const auto second = RunTestMCMC(42, 4, folder.path());
    QVERIFY(!first.empty() && !first[0].empty());
    QVERIFY(first == second);

    // Through the analysis interface, with the seed recorded in the results name
    SourceSinkData data;
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    conductor.SetWorkingFolder(folder.path());
    std::map<std::string, std::string> arguments = {
        {"Number of chains", "8"}, {"Number of samples", "1000"},
        {"Samples to be discarded (burnout)", "100"},
        {"samples_file_name", "test_samples.txt"}, {"Random seed", "1234"}};
    QVERIFY(conductor.Execute("Test CMB Bayesian", arguments));
    Results* named = conductor.GetResults();
    QVERIFY(QString::fromStdString(named->GetName()).contains("random seed 1234"));
    delete named;
    const QJsonObject run1 = ResultsJson(conductor);
    QVERIFY(conductor.Execute("Test CMB Bayesian", arguments));
    const QJsonObject run2 = ResultsJson(conductor);
    QCOMPARE(run1, run2);

    QFile samples(folder.path() + "/test_samples.txt");
    QVERIFY(samples.open(QIODevice::ReadOnly));
    QVERIFY(samples.readLine().startsWith("# SedSAT3 MCMC random seed: 1234"));
}

void SedSAT3Tests::mcmc_differentSeedDifferentResult()
{
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    QVERIFY(RunTestMCMC(42, 4, folder.path()) != RunTestMCMC(43, 4, folder.path()));
}

void SedSAT3Tests::mcmc_independentOfThreadCount()
{
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    const auto one_thread = RunTestMCMC(7, 1, folder.path());
    QVERIFY(one_thread == RunTestMCMC(7, 3, folder.path()));
    QVERIFY(one_thread == RunTestMCMC(7, 8, folder.path()));
}

// =====================================================================
// Follow-up to the review's supplementary documents
// =====================================================================

void SedSAT3Tests::levenbergMarquardt_contributionsSumToOne()
{
    // Reviewer test plan, Test 2: contributions are non-negative and sum to one
    for (transformation trans : {transformation::softmax, transformation::linear})
    {
        SourceSinkData data;
        BuildData(data, PositiveGroups(), "Mixture");
        data.InitializeParametersAndObservations("M1");
        data.SolveLevenberg_Marquardt(trans);
        ResultItem item = data.GetContribution();
        const Contribution* contributions = dynamic_cast<const Contribution*>(item.Result());
        QVERIFY(contributions != nullptr);
        QCOMPARE(int(contributions->size()), 2);
        double sum = 0;
        for (const auto& [source, value] : *contributions)
        {
            QVERIFY2(value >= -1e-12, qPrintable(QString("%1 = %2").arg(QString::fromStdString(source)).arg(value)));
            sum += value;
        }
        delete item.Result();
        QVERIFY(std::fabs(sum - 1.0) < 1e-9);
    }
}

void SedSAT3Tests::levenbergMarquardt_singleSampleSource()
{
    // Reviewer test plan, Test 4d: a source group with a single sample must
    // not crash; it either runs or refuses with a message
    GroupData groups = PositiveGroups();
    groups["Agriculture"] = {{"A1", {{"Al", 8.1}, {"Fe", 4.0}}}};
    SourceSinkData data;
    BuildData(data, groups, "Mixture");
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    std::map<std::string, std::string> arguments = {
        {"Sample", "M1"}, {"Softmax transformation", "true"},
        {"Apply size and organic matter correction", "false"}};
    bool threw = false;
    bool ran = false;
    try { ran = conductor.Execute("Levenberg-Marquardt", arguments); }
    catch (const std::exception&) { threw = true; }
    QVERIFY(!threw);
    QVERIFY(ran || !host.warnings.empty());
}

void SedSAT3Tests::errorAnalysis_sameSeedSameResult()
{
    std::map<std::string, std::string> arguments = {
        {"Sample", "M1"}, {"Softmax transformation", "true"},
        {"Apply size and organic matter correction", "false"},
        {"Percentage eliminated", "25"}, {"Number of realizations", "20"},
        {"Random seed", "99"}};
    auto run = [&](const std::map<std::string, std::string>& args) {
        SourceSinkData data;
        BuildData(data, PositiveGroups(), "Mixture");
        RecordingHost host;
        Conductor conductor(&host);
        conductor.SetData(&data);
        const bool ok = conductor.Execute("Error_Analysis", args);
        Results* results = conductor.GetResults();
        const QString name = QString::fromStdString(results->GetName());
        const QJsonObject json = results->toJsonObject();
        delete results;
        return std::make_tuple(ok, name, json);
    };
    const auto [ok1, name1, json1] = run(arguments);
    const auto [ok2, name2, json2] = run(arguments);
    QVERIFY(ok1 && ok2);
    QVERIFY(name1.contains("random seed 99"));
    QCOMPARE(json1, json2);
}

void SedSAT3Tests::negativeContribution_warned()
{
    // Without the softmax transformation a fit can drive a source below zero.
    // Every tool that solves with Levenberg-Marquardt says so on screen; with
    // the transformation on there is nothing to report.
    // M1 lies outside the two sources, beyond Agriculture, and F1 beyond the
    // rest of Forest, so both are fitted best by a negative contribution.
    GroupData groups = PositiveGroups();
    groups["Mixture"]["M1"] = {{"Al", 12.0}, {"Fe", 5.8}};
    groups["Forest"]["F1"] = {{"Al", 3.0}, {"Fe", 1.7}};
    const std::map<std::string, std::map<std::string, std::string>> commands = {
        {"Levenberg-Marquardt", {{"Sample", "M1"}}},
        {"Levenberg-Marquardt-Batch", {}},
        {"Error_Analysis", {{"Sample", "M1"}, {"Percentage eliminated", "25"},
                            {"Number of realizations", "20"}, {"Random seed", "99"}}},
        {"Source_Verify", {{"Source Group", "Forest"}}},
    };
    const std::map<std::string, std::string> expected = {
        {"Levenberg-Marquardt", "Forest: -"},
        {"Levenberg-Marquardt-Batch", "M1 / Forest: -"},
        {"Error_Analysis", "Forest: negative in 20 of 20 realizations, lowest -"},
        {"Source_Verify", "F1 / Agriculture: -"},
    };
    for (const auto& [command, own_arguments] : commands)
    {
        for (const char* softmax : {"false", "true"})
        {
            std::map<std::string, std::string> arguments = own_arguments;
            arguments["Softmax transformation"] = softmax;
            arguments["Apply size and organic matter correction"] = "false";
            SourceSinkData data;
            BuildData(data, groups, "Mixture");
            RecordingHost host;
            Conductor conductor(&host);
            conductor.SetData(&data);
            QVERIFY2(conductor.Execute(command, arguments), command.c_str());
            if (std::string(softmax) == "true")
            {
                QVERIFY2(!host.Warned("negative contribution"), command.c_str());
                continue;
            }
            QVERIFY2(host.Warned("negative contribution"), command.c_str());
            QVERIFY2(host.Warned(expected.at(command)), host.warnings.back().c_str());
        }
    }
}

void SedSAT3Tests::distribution_uniformCurveIsFinite()
{
    Distribution uniform;
    uniform.distribution = distribution_type::uniform;
    const TimeSeries<double> curve = uniform.EvaluateAsTimeSeries(11, 3.0);
    QCOMPARE(int(curve.size()), 11);
    for (size_t i = 0; i < curve.size(); i++)
        QVERIFY(std::isfinite(curve[i].t));
    QCOMPARE(curve[0].t, 0.0);
    QCOMPARE(curve[10].t, 1.0);
    QCOMPARE(int(uniform.EvaluateAsTimeSeries(1, 3.0).size()), 0);  // no division by zero
}

void SedSAT3Tests::interface_copiesKeepNotes()
{
    Elemental_Profile profile;
    profile.AppendElement("Al", 1.0);
    profile.AppendtoNotes("Al was detected as outlier");
    profile.SetLimit(_range::high, 2.5);
    const Elemental_Profile copied(profile);
    QCOMPARE(copied.GetNotes(), profile.GetNotes());
    Elemental_Profile assigned;
    assigned = profile;
    QCOMPARE(assigned.GetNotes(), profile.GetNotes());
}

// =====================================================================
// Domain review (L. Gorman Sanisaca, October 2026)
// =====================================================================

namespace {

/// Two sources and a target with an isotope (d13C, base element Fe) and an
/// organic matter constituent (TOC)
void BuildIsotopeAndOMData(SourceSinkData& data)
{
    const GroupData groups = {
        {"Agriculture", {{"A1", {{"Al", 8.1}, {"Fe", 4.0}, {"d13C", -25.1}, {"TOC", 1.2}}},
                         {"A2", {{"Al", 7.6}, {"Fe", 4.4}, {"d13C", -25.6}, {"TOC", 1.6}}},
                         {"A3", {{"Al", 8.9}, {"Fe", 3.7}, {"d13C", -24.8}, {"TOC", 1.1}}},
                         {"A4", {{"Al", 8.4}, {"Fe", 4.1}, {"d13C", -25.3}, {"TOC", 1.4}}}}},
        {"Forest", {{"F1", {{"Al", 5.2}, {"Fe", 2.9}, {"d13C", -27.0}, {"TOC", 3.1}}},
                    {"F2", {{"Al", 5.9}, {"Fe", 3.1}, {"d13C", -27.4}, {"TOC", 2.7}}},
                    {"F3", {{"Al", 4.8}, {"Fe", 2.6}, {"d13C", -26.8}, {"TOC", 3.5}}},
                    {"F4", {{"Al", 5.5}, {"Fe", 3.3}, {"d13C", -27.2}, {"TOC", 2.9}}}}},
        {"Mixture", {{"M1", {{"Al", 6.8}, {"Fe", 3.5}, {"d13C", -26.0}, {"TOC", 2.0}}}}},
    };
    BuildData(data, groups, "Mixture");
    element_information* isotope = data.GetElementInformation("d13C");
    isotope->Role = element_information::role::isotope;
    isotope->base_element = "Fe";
    isotope->standard_ratio = 0.011;
    data.GetElementInformation("TOC")->Role = element_information::role::organic_carbon;
    data.PopulateConstituentOrders();
}

} // namespace

void SedSAT3Tests::fingerprinting_isotopeBaseElementExcluded()
{
    // Excluding an isotope's base element (as the element selection steps
    // can) used to crash fingerprinting; it is now refused with a message
    const std::vector<std::pair<std::string, std::map<std::string, std::string>>> commands = {
        {"Levenberg-Marquardt", {{"Sample", "M1"}, {"Softmax transformation", "true"},
                                 {"Apply size and organic matter correction", "false"}}},
        {"Levenberg-Marquardt-Batch", {{"Softmax transformation", "true"},
                                       {"Apply size and organic matter correction", "false"}}},
        {"Error_Analysis", {{"Sample", "M1"}, {"Softmax transformation", "true"},
                            {"Apply size and organic matter correction", "false"},
                            {"Pecentage eliminated", "25"}, {"Number of realizations", "5"},
                            {"Random seed", "1"}}},
        {"Source_Verify", {{"Source Group", "Forest"}, {"Softmax transformation", "true"},
                           {"Apply size and organic matter correction", "false"}}},
    };
    for (const auto& [command, arguments] : commands)
    {
        SourceSinkData data;
        BuildIsotopeAndOMData(data);
        data.GetElementInformation("Fe")->include_in_analysis = false;
        RecordingHost host;
        Conductor conductor(&host);
        conductor.SetData(&data);
        QVERIFY2(!conductor.Execute(command, arguments), command.c_str());
        QVERIFY2(host.Warned("base element 'Fe' of isotope 'd13C'"), command.c_str());
    }

    // With the base element included, Levenberg-Marquardt runs
    SourceSinkData data;
    BuildIsotopeAndOMData(data);
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    QVERIFY(conductor.Execute("Levenberg-Marquardt", commands[0].second));
}

void SedSAT3Tests::fingerprinting_organicCarbonAsIsotopeBase()
{
    // delta 13C with the organic matter constituent (TOC) as its base element,
    // with and without the size and organic matter correction: TOC is not a
    // tracer, but its content weights the delta values of the sources
    for (const char* correct : {"false", "true"})
    {
        SourceSinkData data;
        BuildIsotopeAndOMData(data);
        data.GetElementInformation("d13C")->base_element = "TOC";
        RecordingHost host;
        Conductor conductor(&host);
        conductor.SetData(&data);
        QVERIFY(conductor.Execute("MLR", {{"Equation", "Power"}, {"Organic Matter constituent", "TOC"},
                                          {"Particle Size constituent", ""}, {"P-value threshold", "0.05"},
                                          {"Use only selected samples", "false"}}));
        QVERIFY2(conductor.Execute("Levenberg-Marquardt", {{"Sample", "M1"}, {"Softmax transformation", "true"},
                                                           {"Apply size and organic matter correction", correct}}),
                 correct);
        const QJsonObject results = ResultsJson(conductor);
        bool found = false;
        for (const QString& key : results.keys())
        {
            if (!key.contains("Isotopes"))
                continue;
            const QJsonValue modeled = results[key].toObject()["Modeled"].toObject()["Element Contents"].toObject()["d13C"];
            QVERIFY2(modeled.isDouble() && std::isfinite(modeled.toDouble()), qPrintable(key));
            // A mixture of -25.3 and -27.1 (the source means) lies between them
            QVERIFY(modeled.toDouble() < -24.0 && modeled.toDouble() > -28.0);
            found = true;
        }
        QVERIFY(found);
    }
}

void SedSAT3Tests::omSizeCorrection_isotopesNotCorrectedByDefault()
{
    // After the regressions, isotopes are not set to be corrected, whatever
    // their p-values; elements keep the p-value rule
    SourceSinkData data;
    BuildIsotopeAndOMData(data);
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    QVERIFY(conductor.Execute("MLR", {{"Equation", "Linear"}, {"Organic Matter constituent", "TOC"},
                                      {"Particle Size constituent", ""}, {"P-value threshold", "1.0"},
                                      {"Use only selected samples", "false"}}));
    for (const char* group : {"Agriculture", "Forest"})
    {
        MultipleLinearRegressionSet* models = data.GetSampleSet(group)->GetRegressionModels();
        QVERIFY(models != nullptr && models->count("d13C") == 1 && models->count("Al") == 1);
        QVERIFY(!models->at("d13C").Effective(0));
        QVERIFY(models->at("Al").Effective(0));   // a threshold of 1 accepts any p-value
    }
}

void SedSAT3Tests::dfaConfusionMatrix()
{
    // Two well-separated groups: every sample classified correctly
    {
        SourceSinkData data;
        BuildData(data, PositiveGroups(), "Mixture");
        const CMBMatrix confusion = data.DFAConfusionMatrix();
        QCOMPARE(confusion.getnumrows(), 2);
        QCOMPARE(confusion.getnumcols(), 3);
        QCOMPARE(confusion.matr[0][0], 4.0);   // Agriculture
        QCOMPARE(confusion.matr[1][1], 4.0);   // Forest
        QCOMPARE(confusion.matr[0][1] + confusion.matr[1][0], 0.0);
        QCOMPARE(confusion.matr[0][2], 100.0);
        QCOMPARE(confusion.matr[1][2], 100.0);
    }
    // A sample that lies with the other group is misclassified, and every
    // row still counts all of its group's samples
    {
        GroupData groups = PositiveGroups();
        groups["Agriculture"]["A5"] = {{"Al", 5.3}, {"Fe", 3.0}};
        SourceSinkData data;
        BuildData(data, groups, "Mixture");
        const CMBMatrix confusion = data.DFAConfusionMatrix();
        QCOMPARE(confusion.matr[0][0] + confusion.matr[0][1], 5.0);
        QCOMPARE(confusion.matr[0][1], 1.0);
        QCOMPARE(confusion.matr[0][2], 80.0);
    }
}

void SedSAT3Tests::mcmcDiagnostics()
{
    RandomStream stream(12345, 0);
    const int chains = 4, draws = 4000;

    // Independent draws: R-hat close to 1, effective sample size close to the
    // number of draws
    {
        std::vector<std::vector<double>> x(chains);
        for (auto& chain : x)
            for (int i = 0; i < draws; i++)
                chain.push_back(stream.Normal(0, 1));
        const auto d = mcmcdiagnostics::Diagnose(x);
        QVERIFY2(std::fabs(d.rhat - 1.0) < 0.01, qPrintable(QString::number(d.rhat)));
        QVERIFY2(d.effective_sample_size > 0.8 * chains * draws && d.effective_sample_size < 1.2 * chains * draws,
                 qPrintable(QString::number(d.effective_sample_size)));
    }
    // Chains around different levels: R-hat well above 1
    {
        std::vector<std::vector<double>> x(chains);
        for (int c = 0; c < chains; c++)
            for (int i = 0; i < draws; i++)
                x[c].push_back(double(c) + stream.Normal(0, 1));
        QVERIFY(mcmcdiagnostics::Diagnose(x).rhat > 1.2);
    }
    // AR(1) draws with phi = 0.9: ESS about N (1 - phi) / (1 + phi)
    {
        const double phi = 0.9;
        std::vector<std::vector<double>> x(chains);
        for (auto& chain : x)
        {
            double v = 0;
            for (int i = 0; i < 20 * draws; i++)
            {
                v = phi * v + stream.Normal(0, 1);
                chain.push_back(v);
            }
        }
        const double expected = chains * 20.0 * draws * (1 - phi) / (1 + phi);
        const double ess = mcmcdiagnostics::Diagnose(x).effective_sample_size;
        QVERIFY2(ess > 0.8 * expected && ess < 1.25 * expected,
                 qPrintable(QString("%1 vs %2").arg(ess).arg(expected)));
    }
    // Too few chains or draws: not available
    QVERIFY(std::isnan(mcmcdiagnostics::Diagnose({{1.0, 2.0, 3.0, 4.0}}).rhat));
}

void SedSAT3Tests::mcmc_correlatedProposalReproducible()
{
    // Long enough for the covariance-adapted proposal to take over (it is
    // refreshed every 1,000 samples after the burn-in): the samples are
    // still identical for a seed, whatever the number of threads
    QTemporaryDir folder;
    const auto one = RunTestMCMC(31, 1, folder.path(), 6000, 1000);
    const auto three = RunTestMCMC(31, 3, folder.path(), 6000, 1000);
    QCOMPARE(one, three);
    QCOMPARE(RunTestMCMC(31, 2, folder.path(), 6000, 1000), one);
}

void SedSAT3Tests::mcmc_resultsHaveConvergenceDiagnostics()
{
    SourceSinkData data;
    BuildData(data, PositiveGroups(), "Mixture");
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    QTemporaryDir folder;
    conductor.SetWorkingFolder(folder.path());
    QVERIFY(conductor.Execute("CMB Bayesian", {{"Apply size and organic matter correction", "false"},
        {"Dissolve Chains", "false"}, {"Number of chains", "4"}, {"Number of samples", "4000"},
        {"Random seed", "11"}, {"Sample", "M1"}, {"Samples File Name", "samples.txt"},
        {"Samples to be discarded (burnout)", "1000"}}));
    const QJsonObject results = ResultsJson(conductor);
    bool rhat = false, ess = false;
    for (const QString& key : results.keys())
    {
        rhat = rhat || key.contains("Convergence: split R-hat");
        ess = ess || key.contains("Convergence: effective sample size");
    }
    QVERIFY(rhat && ess);
}

void SedSAT3Tests::excludedTargetSample()
{
    // An excluded target sample used to vanish from the corrected dataset, so
    // an analysis run on it, or a Bayesian batch, crashed. Single-sample tools
    // still run on it; the batch tools skip it.
    GroupData groups = PositiveGroups();
    groups["Mixture"]["M2"] = {{"Al", 6.1}, {"Fe", 3.3}};
    SourceSinkData data;
    BuildData(data, groups, "Mixture");
    data.GetSampleSet("Mixture")->GetProfile("M2")->SetIncludedInAnalysis(false);
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    QVERIFY(conductor.Execute("Levenberg-Marquardt", {{"Sample", "M2"}, {"Softmax transformation", "true"},
                                                      {"Apply size and organic matter correction", "false"}}));
    QTemporaryDir folder;
    conductor.SetWorkingFolder(folder.path());
    QVERIFY(conductor.Execute("CMB Bayesian-Batch", {{"Apply size and organic matter correction", "false"},
        {"Dissolve Chains", "false"}, {"Number of chains", "2"}, {"Number of samples", "1000"},
        {"Random seed", "5"}, {"Samples File Name", "samples.txt"}, {"Samples to be discarded (burnout)", "200"}}));
    QVERIFY(QDir(folder.path() + "/M1").exists());
    QVERIFY(!QDir(folder.path() + "/M2").exists());
}

void SedSAT3Tests::multiwayDiscriminantPower_runs()
{
    // The multi-way tool read two group arguments its form does not have,
    // which closed the program
    SourceSinkData data;
    BuildData(data, PositiveGroups(), "Mixture");
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    const std::map<std::string, std::string> arguments = {
        {"Box-cox transformation", "false"}, {"Include target samples", "false"},
        {"OM and Size Correct based on target sample", ""}, {"P-value threshold", "0.05"},
        {"Use only selected samples", "false"}};
    QVERIFY(conductor.Execute("EDPM", arguments));
    QVERIFY(ResultsJson(conductor).size() >= 3);
}

void SedSAT3Tests::correlationMatrix_correctedWithSelectedElements()
{
    // With "Use only selected elements", the correlation matrix filtered out
    // the organic matter constituent before the correction that needs it
    SourceSinkData data;
    BuildIsotopeAndOMData(data);
    RecordingHost host;
    Conductor conductor(&host);
    conductor.SetData(&data);
    QVERIFY(conductor.Execute("MLR", {{"Equation", "Linear"}, {"Organic Matter constituent", "TOC"},
                                      {"Particle Size constituent", ""}, {"P-value threshold", "0.05"},
                                      {"Use only selected samples", "false"}}));
    data.GetElementInformation("TOC")->include_in_analysis = false;
    QVERIFY(conductor.Execute("CorMat", {{"Source/Target group", "Forest"},
                                         {"OM and Size Correct based on target sample", "M1"},
                                         {"Threshold", "0.75"}, {"Use only selected elements", "true"},
                                         {"Use only selected samples", "true"}}));
}

// =====================================================================
// Excel import
// =====================================================================

#ifdef SEDSAT3_TEST_EXCEL
namespace {

using Sheet = std::vector<std::vector<QVariant>>;  // rows, starting with the header

/// Writes the sheets to a workbook, reloads it, imports them, and returns
/// the error title ("" on success)
QString ImportWorkbook(const std::vector<std::pair<QString, Sheet>>& sheets, SourceSinkData& data,
                       QString* message = nullptr)
{
    QTemporaryDir folder;
    const QString path = folder.path() + "/test.xlsx";
    {
        QXlsx::Document writer;
        for (size_t k = 0; k < sheets.size(); k++)
        {
            writer.addSheet(sheets[k].first);
            writer.selectSheet(sheets[k].first);
            for (size_t r = 0; r < sheets[k].second.size(); r++)
                for (size_t c = 0; c < sheets[k].second[r].size(); c++)
                    if (sheets[k].second[r][c].isValid())
                        writer.write(int(r) + 1, int(c) + 1, sheets[k].second[r][c]);
        }
        writer.saveAs(path);
    }
    QXlsx::Document reader(path);
    reader.load();
    QStringList names;
    for (const auto& sheet : sheets)
        names << sheet.first;
    ExcelImportError error;
    const bool ok = ImportExcelSheets(reader, names, data, error);
    if (message)
        *message = error.message;
    return ok ? QString() : error.title;
}

Sheet GoodSheet(const QString& prefix)
{
    return {{"sample", "Al", "Fe", "TOC"},
            {prefix + "1", 8.1, 4.0, 1.2},
            {prefix + "2", 7.6, 4.4, 1.5},
            {prefix + "3", 8.9, 3.7, 1.1}};
}

} // namespace
#endif

void SedSAT3Tests::excelImport()
{
#ifndef SEDSAT3_TEST_EXCEL
    QSKIP("QXlsx is not built in this configuration (Qt private headers not found)");
#else
    // A well-formed workbook imports every value
    {
        SourceSinkData data;
        QCOMPARE(ImportWorkbook({{"Bank", GoodSheet("B")}, {"Mixture", GoodSheet("M")}}, data), QString());
        QCOMPARE(int(data.size()), 2);
        QCOMPARE(int(data.GetSampleSet("Bank")->size()), 3);
        QCOMPARE(data.GetSampleSet("Bank")->GetProfile("B2")->GetValue("Fe"), 4.4);
    }

    // Test 4a: a column removed from one sheet only is refused by name
    {
        Sheet missing = GoodSheet("M");
        for (auto& row : missing)
            row.erase(row.begin() + 3);  // drop TOC
        SourceSinkData data;
        QCOMPARE(ImportWorkbook({{"Bank", GoodSheet("B")}, {"Mixture", missing}}, data), QString("Element Mismatch"));
        QVERIFY(data.empty());
    }

    // Test 4a: the same column removed from every sheet imports without it
    {
        Sheet a = GoodSheet("B"), b = GoodSheet("M");
        for (auto* sheet : {&a, &b})
            for (auto& row : *sheet)
                row.erase(row.begin() + 3);
        SourceSinkData data;
        QCOMPARE(ImportWorkbook({{"Bank", a}, {"Mixture", b}}, data), QString());
        QVERIFY(data.GetSampleSet("Bank")->GetProfile("B1")->count("TOC") == 0);
    }

    // A gap in the header used to drop the columns after it silently
    {
        Sheet gap = GoodSheet("B");
        gap[0][2] = QVariant();  // no name for the Fe column
        SourceSinkData data;
        QCOMPARE(ImportWorkbook({{"Bank", gap}}, data), QString("Missing Column Name"));
    }

    // A row without a sample name used to drop the samples below it silently
    {
        Sheet gap = GoodSheet("B");
        gap.insert(gap.begin() + 2, std::vector<QVariant>{QVariant(), QVariant(), QVariant(), QVariant()});
        SourceSinkData data;
        QCOMPARE(ImportWorkbook({{"Bank", gap}}, data), QString("Missing Sample Name"));
    }

    // A repeated sample name used to drop the second sample silently
    {
        Sheet duplicate = GoodSheet("B");
        duplicate[3][0] = "B1";
        SourceSinkData data;
        QCOMPARE(ImportWorkbook({{"Bank", duplicate}}, data), QString("Duplicate Sample"));
    }

    // Test 4b: empty, NaN and text cells are refused with their location
    {
        Sheet empty = GoodSheet("B");
        empty[2][2] = QVariant();
        SourceSinkData data;
        QString message;
        QCOMPARE(ImportWorkbook({{"Bank", empty}}, data, &message), QString("Empty Cell"));
        QVERIFY(message.contains("Row: 3") && message.contains("Column: 3"));
    }
    for (const char* bad : {"NaN", "inf", "31NaN50", "1,5"})
    {
        Sheet invalid = GoodSheet("B");
        invalid[1][1] = QString(bad);
        SourceSinkData data;
        QCOMPARE(ImportWorkbook({{"Bank", invalid}}, data), QString("Invalid Data"));
    }
#endif
}

// The import dialog used to preselect the first sheet as the target, so a
// workbook whose first sheet is a source group (Forest, Target, Banks, ...)
// silently made that source group the target: it then disappeared from every
// source list, and the unmixing ran against the wrong samples.
void SedSAT3Tests::targetSheetGuess()
{
    // The target sheet is found by name, wherever it sits in the workbook
    QCOMPARE(GuessTargetSheet({"Forest", "Target", "Banks", "Crop", "Pasture"}), 1);
    QCOMPARE(GuessTargetSheet({"Target", "Banks"}), 0);
    QCOMPARE(GuessTargetSheet({"Banks", "Crop", "Sink"}), 2);
    QCOMPARE(GuessTargetSheet({"Bank", "Mixture"}), 1);

    // Case and surrounding spaces do not matter, and a longer name still counts
    QCOMPARE(GuessTargetSheet({"Forest", "  TARGET "}), 1);
    QCOMPARE(GuessTargetSheet({"Forest", "Target samples"}), 1);
    QCOMPARE(GuessTargetSheet({"Sink_2013", "Forest"}), 0);

    // No guess rather than a wrong one: nothing matches, or more than one does
    QCOMPARE(GuessTargetSheet({"Forest", "Banks", "Crop"}), -1);
    QCOMPARE(GuessTargetSheet({"Target", "Target old"}), -1);
    QCOMPARE(GuessTargetSheet({"Target", "Mixture"}), -1);
    QCOMPARE(GuessTargetSheet({}), -1);
}

int main(int argc, char* argv[])
{
    // The check-box test creates a widget; no display is needed
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication application(argc, argv);
    SedSAT3Tests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_sedsat3.moc"

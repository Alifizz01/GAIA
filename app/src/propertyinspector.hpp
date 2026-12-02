#pragma once
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QLabel;
class QTreeWidget;
class QTreeWidgetItem;

struct Param {
    QString key, label, unit, group;
    double value = 0, min = 0, max = 0;
    int decimals = 2;
    bool readOnly = false;
    bool showSign = false;  // added for GAIA Studio: a positive value is written with a "+"
    QStringList options;  // added for GAIA Studio: not empty = a choice; value is the index, min and max are ignored
};

// Two-column table (Property | Value) with group header rows.
// Values are edited in place; the editor clamps to [min, max].
class PropertyInspector : public QWidget {
    Q_OBJECT
public:
    explicit PropertyInspector(QWidget* parent = nullptr);
    void setObject(const QString& title, const QVector<Param>& params);
    void setValue(const QString& key, double v);  // does not emit paramChanged
    // Added for GAIA Studio: the labels of the rows and whether every label and value is fully visible
    // (no elision) at the present column widths.
    QStringList labels() const;
    bool allTextFits() const;

signals:
    void paramChanged(const QString& key, double value);

private:
    void fitColumns();
    QLabel* title_;
    QTreeWidget* tree_;
    QHash<QString, QTreeWidgetItem*> items_;
    bool loading_ = false;
};

#pragma once
#include <QWidget>

#include "gaia/api.hpp"

class QLabel;
class QTableWidget;

// The Pack tab: one summary line and one row per cell. The true SOC is a thin bar with the BMS estimate as a
// tick; a cell with a fault or outside a protection limit is written in red.
class PackTable : public QWidget {
    Q_OBJECT
public:
    explicit PackTable(QWidget* parent = nullptr);

    void refresh(const gaia::PackState& state, const gaia::ProtectionConfig& limits);
    void selectCell(int index);  // 0-based, does not emit cellSelected
    QTableWidget* table() const { return table_; }
    QString summary() const;
    bool rowIsRed(int row) const;

signals:
    void cellSelected(int index);  // 0-based

private:
    QLabel* summary_;
    QTableWidget* table_;
    bool filling_ = false;
};

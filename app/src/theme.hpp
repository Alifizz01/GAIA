#pragma once
#include <QColor>

class QApplication;

// Fusion style, light palette, Segoe UI 9 pt, one accent colour.
void applyTheme(QApplication& app);

namespace theme {
inline const QColor accent("#1f4e79");
inline const QColor line("#c8c8c8");
inline const QColor text("#1a1a1a");
inline const QColor mutedText("#6a6a6a");
inline const QColor alarm("#d01f1f");  // the only alarm colour: text of a fault

// The series palette of PlotWidget (same six colours), for callers that colour a series themselves.
inline QColor seriesColor(int i)
{
    static const char* const c[] = {"#1b6ec2", "#c8461e", "#2e8b57", "#8a4fb0", "#b8860b", "#00838f"};
    return QColor(c[((i % 6) + 6) % 6]);
}
}  // namespace theme

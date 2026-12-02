#pragma once
#include <QString>

// Fixed-point text of a number with a sensible precision, and never "-0", "-0.0" or "-0.00": a value that
// rounds to zero at the shown precision is written as a plain zero. Every number the app shows goes through this.
inline QString fixedNumber(double v, int decimals)
{
    QString s = QString::number(v, 'f', decimals);
    if (s.startsWith('-')) {
        bool zero = true;
        for (const QChar c : s)
            if (c.isDigit() && c != '0') zero = false;
        if (zero) s.remove(0, 1);
    }
    return s;
}

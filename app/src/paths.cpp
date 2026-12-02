#include "paths.hpp"

#include <QCoreApplication>
#include <QDir>

#include "gaia/data_dir.hpp"

namespace paths {
void init()
{
    const QDir data(QCoreApplication::applicationDirPath() + "/data");
    if (data.exists()) gaia::set_data_dir(QDir::toNativeSeparators(data.absolutePath()).toStdString());
}
}  // namespace paths

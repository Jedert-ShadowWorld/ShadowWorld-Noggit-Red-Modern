// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/ui/windows/about/About.h>

#include <noggit/application/BuildVersion.hpp>

#include <ui_About.h>

namespace Noggit
{
  namespace Ui
  {
    about::about(QWidget* parent)
      : QDialog(parent)
    {
      setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
      ::Ui::About AboutUi;
     
      AboutUi.setupUi(this);
      AboutUi.version->setText(QStringLiteral("v. ") + QString::fromUtf8(Noggit::buildVersion()));
      AboutUi.build_date->setText(QStringLiteral("build date:   ") + QString::fromLatin1(Noggit::buildTimestamp()));
    }
  }
}

// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
class QWidget;
class QString;

namespace Noggit::InterfaceLanguage
{
  void install();
  QString label();
  void choose(QWidget* parent);
}

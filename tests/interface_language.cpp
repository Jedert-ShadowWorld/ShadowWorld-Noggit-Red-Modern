// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/application/InterfaceLanguage.hpp>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QTranslator>
#include <iostream>

int main(int argc, char** argv)
{
  QApplication app(argc, argv);
  QTemporaryDir tmp;
  if (!tmp.isValid()) return 1;
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
  app.setOrganizationName("NoggitTest");
  app.setApplicationName("Languages");
  QSettings settings;
  QFile file(":/languages/catalog.json");
  if (!file.open(QIODevice::ReadOnly)) return 2;
  auto const packs = QJsonDocument::fromJson(file.readAll()).object();
  if (packs.size() < 20 || !packs.contains("hu")) return 3;
  auto const keys = packs.value("hu").toObject().keys();
  if (keys.size() < 100) return 4;
  for (auto it = packs.begin(); it != packs.end(); ++it)
  {
    auto const pack = it.value().toObject();
    if (pack.keys() != keys) return 5;
    settings.setValue("interface/language", it.key());
    Noggit::InterfaceLanguage::install();
    for (auto const& key : keys)
    {
      auto const expected = pack.value(key).toString();
      if (expected.trimmed().isEmpty() || QApplication::translate("Noggit", key.toUtf8().constData()) != expected)
      {
        std::cerr << it.key().toStdString() << " " << key.toStdString() << std::endl;
        return 6;
      }
    }
    if (QObject::tr("Keep this untranslated") != "Keep this untranslated") return 7;
    for (auto* translator : app.findChildren<QTranslator*>(QString(), Qt::FindDirectChildrenOnly))
    {
      app.removeTranslator(translator);
      delete translator;
    }
  }
  settings.setValue("interface/language", "en");
  settings.setValue("keyboard_locale", "AZERTY");
  for (bool accept : {false, true})
  {
    QTimer::singleShot(0, [&] {
      auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
      if (!dialog) std::abort();
      auto* combo = dialog->findChild<QComboBox*>();
      if (!combo || combo->count() < packs.size()+1 || combo->currentData().toString() != "en") std::abort();
      combo->setCurrentIndex(combo->findData("hu"));
      if (accept) dialog->accept();
      else dialog->reject();
    });
    Noggit::InterfaceLanguage::choose(nullptr);
    if (settings.value("interface/language").toString() != (accept ? "hu" : "en")) return 8;
  }
  Noggit::InterfaceLanguage::install();
  if (QObject::tr("Language") != QString::fromUtf8("Nyelv") || settings.value("keyboard_locale") != "AZERTY") return 9;
  return 0;
}

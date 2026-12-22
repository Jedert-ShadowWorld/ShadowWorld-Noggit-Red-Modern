#include "scoped_blp_texture_reference.hpp"

#include <noggit/TextureManager.h>
#include <noggit/application/NoggitApplication.hpp>
#include <ClientData.hpp>
#include <QFileInfo>

namespace
{
  BlizzardArchive::Listfile::FileKey canonical_texture_key(BlizzardArchive::Listfile::FileKey key)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    auto const* listfile = client ? client->listfile() : nullptr;
    if (!listfile)
      return key;

    key.deduceOtherComponent(listfile);
    // Preserve explicit paths: a project file can override a listfile alias.
    // Reconstruct to normalize paths supplied by ID-to-path deduction as well.
    if (key.hasFilepath())
      return {key.filepath(), key.fileDataID()};
    return key;
  }
}

scoped_blp_texture_reference::scoped_blp_texture_reference(std::string const& filename, Noggit::NoggitRenderContext context)
  : scoped_blp_texture_reference(BlizzardArchive::Listfile::FileKey(filename), context)
{
}

scoped_blp_texture_reference::scoped_blp_texture_reference(
    BlizzardArchive::Listfile::FileKey const& file_key,
    Noggit::NoggitRenderContext context)
  : _blp_texture(TextureManager::_.emplace(canonical_texture_key(file_key), context))
  , _context(context)
{
}

scoped_blp_texture_reference::scoped_blp_texture_reference(scoped_blp_texture_reference const& other)
  : _blp_texture(other._blp_texture ? TextureManager::_.emplace(other._blp_texture->file_key(), other._context) : nullptr)
  , _context(other._context)
{
}

void scoped_blp_texture_reference::Deleter::operator() (blp_texture* texture) const
{
  TextureManager::_.erase(texture->file_key(), texture->getContext());
}

blp_texture* scoped_blp_texture_reference::operator->() const
{
  return _blp_texture.get();
}

blp_texture* scoped_blp_texture_reference::get() const
{
  return _blp_texture.get();
}

bool scoped_blp_texture_reference::operator== (scoped_blp_texture_reference const& other) const
{
  if (_context != other._context)
    return false;
  if (_blp_texture == other._blp_texture)
    return true;
  if (!_blp_texture || !other._blp_texture)
    return false;

  // References acquired before a listfile update may still have path-only keys.
  auto const key = canonical_texture_key(_blp_texture->file_key());
  auto const other_key = canonical_texture_key(other._blp_texture->file_key());
  if (!(key == other_key))
    return false;
  if (key.hasFilepath() == other_key.hasFilepath()
      && (!key.hasFilepath() || key.filepath() == other_key.filepath()))
    return true;

  // Two names for the same CASC ID are equivalent unless a project override
  // resolves either name to a different on-disk texture.
  auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
  if (!client)
    return true;
  QFileInfo const file(QString::fromStdString(client->getDiskPath(key)));
  QFileInfo const other_file(QString::fromStdString(client->getDiskPath(other_key)));
  if (!file.isFile() && !other_file.isFile())
    return true;
  return file.isFile() && other_file.isFile()
      && file.canonicalFilePath() == other_file.canonicalFilePath();
}

// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once
#include <noggit/AsyncLoader.h>
#include <noggit/AsyncObject.h>
#include <noggit/ContextObject.hpp>
#include <noggit/Log.h>
#include <noggit/Model.h>

#include <Listfile.hpp>

#include <functional>
#include <string>
#include <type_traits>
#include <unordered_map>

struct pair_hash
{
  std::size_t operator() (const std::pair<int, BlizzardArchive::Listfile::FileKey> &p) const noexcept
  {
    auto h1 = std::hash<int>{}(p.first);
    auto h2 = std::hash<std::string>{}(p.second.hasFilepath() ? p.second.filepath() : "");
    auto h3 = std::hash<int>{}(p.second.fileDataID());

    return h1 ^ h2 ^ h3;
  }
};

// FileKey's alias equality can ignore one component; pooled keys must compare
// exactly the same components as pair_hash, including the render context.
struct pair_equal
{
  bool operator()(std::pair<int, BlizzardArchive::Listfile::FileKey> const& left,
                  std::pair<int, BlizzardArchive::Listfile::FileKey> const& right) const noexcept
  {
    auto const& a = left.second;
    auto const& b = right.second;
    return left.first == right.first && a.fileDataID() == b.fileDataID()
      && a.hasFilepath() == b.hasFilepath()
      && (!a.hasFilepath() || a.filepath() == b.filepath());
  }
};

namespace Noggit
{

  template<typename T>
  struct AsyncObjectMultimap
  {
    AsyncObjectMultimap() = default;
    ~AsyncObjectMultimap()
    {
      /*
      apply ( [&] (std::string const& key, T const&)
              {
                auto pair = std::make_pair(context, key);
                LogDebug << key << ": " << _counts.at(pair) << std::endl;
              }
            );
      */
    }

    template<typename... Args>
      T* emplace (BlizzardArchive::Listfile::FileKey const& file_key, Noggit::NoggitRenderContext context, Args&&... args)
    {
      std::scoped_lock const lock(_mutex);
      auto pair = std::make_pair(context, file_key);
      //LogDebug << "Emplacing " << normalized << " into context" << context << std::endl;

      {
        if ([&] { return _counts[pair]++; }())
        {
          return &_elements.at (pair);
        }
      }

      T* const obj ([&]
                    {
                      if constexpr (std::is_constructible_v<T,
                                                           BlizzardArchive::Listfile::FileKey const&,
                                                           Noggit::NoggitRenderContext,
                                                           Args...>)
                      {
                        return &_elements.emplace(std::piecewise_construct,
                                                  std::forward_as_tuple(pair),
                                                  std::forward_as_tuple(file_key, context,
                                                                        std::forward<Args>(args)...))
                                          .first->second;
                      }
                      else
                      {
                        return &_elements.emplace(std::piecewise_construct,
                                                  std::forward_as_tuple(pair),
                                                  std::forward_as_tuple(file_key.filepath(), context,
                                                                        std::forward<Args>(args)...))
                                          .first->second;
                      }
                    }());

      AsyncLoader::instance->queue_for_load(static_cast<AsyncObject*>(obj));

      return obj; 
    }
    void erase (BlizzardArchive::Listfile::FileKey const& file_key, Noggit::NoggitRenderContext context)
    {
      auto pair = std::make_pair(context, file_key);
      //LogDebug << "Erasing " << normalized << " from context" << context << std::endl;

      // Extracted under the lock so a concurrent emplace of the same key
      // creates a new object instead of reusing the one being destroyed.
      typename decltype(_elements)::node_type node;

      {
        std::scoped_lock lock(_mutex);

        auto count_it = _counts.find(pair);
        if (count_it == _counts.end())
        {
          // reference bookkeeping is broken for this key. Don't throw: erase is
          // called from destructors and an exception here terminates the app.
          // Deliberately leaks any orphaned _elements entry instead.
          LogError << "AsyncObjectMultimap: releasing a reference to \""
                   << file_key.stringRepr() << "\" (context " << context
                   << ") that is not in the map" << std::endl;
          return;
        }

        if (--count_it->second == 0)
        {
          _counts.erase(count_it);
          node = _elements.extract(pair);
        }
      }

      // A worker may still access the object after finishedLoading() is set.
      if (node && AsyncLoader::instance)
        AsyncLoader::instance->ensure_deletable(static_cast<AsyncObject*>(&node.mapped()));
    }
    void apply (std::function<void (BlizzardArchive::Listfile::FileKey const&, T&)> fun)
    {
      std::scoped_lock lock(_mutex);

      for (auto& element : _elements)
      {
        fun (element.first.second, element.second);
      }
    }
    void apply (std::function<void (BlizzardArchive::Listfile::FileKey const&, T const&)> fun) const
    {
      std::scoped_lock lock(_mutex);
      for (auto const& element : _elements)
      {
        fun (element.first.second, element.second);
      }
    }

    void context_aware_apply(std::function<void (BlizzardArchive::Listfile::FileKey const&, T&)> fun, Noggit::NoggitRenderContext context)
    {
      std::scoped_lock lock(_mutex);

      for (auto& element : _elements)
      {
        if (element.first.first != context)
          continue;

        fun (element.first.second, element.second);
      }
    }
    void context_aware_apply(std::function<void (BlizzardArchive::Listfile::FileKey const&, T const&)> fun, Noggit::NoggitRenderContext context) const
    {
      std::scoped_lock lock(_mutex);
      for (auto const& element : _elements)
      {
        if (element.first.first != context)
          continue;

        fun (element.first.second, element.second);
      }
    }

  private:
    std::unordered_map<std::pair<int, BlizzardArchive::Listfile::FileKey>, T, pair_hash, pair_equal> _elements;
    std::unordered_map<std::pair<int, BlizzardArchive::Listfile::FileKey>, std::size_t, pair_hash, pair_equal> _counts;
    std::mutex mutable _mutex;
  };

}

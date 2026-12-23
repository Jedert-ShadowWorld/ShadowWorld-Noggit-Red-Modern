// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace Noggit
{
  // A persistent CPU-only pool. run() joins the frame's work before any GL draw.
  class FrameWorkers
  {
  public:
    static unsigned defaultCount(unsigned logical = std::thread::hardware_concurrency())
    {
      return logical > 2 ? std::min(8u, logical - 2) : 0;
    }
    explicit FrameWorkers(unsigned count = defaultCount())
    {
      try
      {
        for (unsigned i = 0; i < count; ++i)
          _threads.emplace_back([this] { worker(); });
      }
      catch (...)
      {
        stop();
        throw;
      }
    }
    ~FrameWorkers() { stop(); }
    FrameWorkers(FrameWorkers const&) = delete;
    FrameWorkers& operator=(FrameWorkers const&) = delete;
    unsigned size() const { return static_cast<unsigned>(_threads.size()); }

    void run(std::size_t count, std::function<void(std::size_t)> job)
    {
      std::lock_guard<std::mutex> dispatch(_dispatch);
      if (_threads.empty() || count < 8)
      {
        for (std::size_t i = 0; i < count; ++i) job(i);
        return;
      }
      {
        std::lock_guard<std::mutex> lock(_guard);
        _job = std::move(job);
        _count = count;
        _next = 0;
        _remaining = _threads.size();
        _error = nullptr;
        ++_generation;
      }
      _ready.notify_all();
      work(); // The calling thread contributes, rather than just waiting.
      std::unique_lock<std::mutex> lock(_guard);
      _done.wait(lock, [this] { return _remaining == 0; });
      auto error = _error;
      _job = {};
      lock.unlock();
      if (error) std::rethrow_exception(error);
    }

  private:
    void work()
    {
      for (auto i = _next.fetch_add(1); i < _count; i = _next.fetch_add(1))
      {
        try { _job(i); }
        catch (...)
        {
          std::lock_guard<std::mutex> lock(_guard);
          if (!_error) _error = std::current_exception();
        }
      }
    }
    void worker()
    {
      std::size_t generation = 0;
      std::unique_lock<std::mutex> lock(_guard);
      while (true)
      {
        _ready.wait(lock, [&] { return _stopping || _generation != generation; });
        if (_stopping) return;
        generation = _generation;
        lock.unlock();
        work();
        lock.lock();
        if (--_remaining == 0) _done.notify_one();
      }
    }
    void stop()
    {
      { std::lock_guard<std::mutex> lock(_guard); _stopping = true; }
      _ready.notify_all();
      for (auto& thread : _threads) if (thread.joinable()) thread.join();
    }
    std::vector<std::thread> _threads;
    std::mutex _guard, _dispatch;
    std::condition_variable _ready, _done;
    std::function<void(std::size_t)> _job;
    std::atomic<std::size_t> _next{0};
    std::size_t _count = 0, _remaining = 0, _generation = 0;
    std::exception_ptr _error;
    bool _stopping = false;
  };
}

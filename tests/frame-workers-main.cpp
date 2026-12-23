// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/FrameWorkers.hpp>
#include <atomic>
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>

int main()
{
  try
  {
    if (Noggit::FrameWorkers::defaultCount(12) != 8 || Noggit::FrameWorkers::defaultCount(1) != 0)
      throw std::runtime_error("Unexpected CPU budget");
    Noggit::FrameWorkers pool(4);
    std::vector<double> serial(257), parallel(257);
    auto calculate = [](std::size_t i)
    {
      double value = i;
      for (int j = 0; j < 200; ++j) value = std::sin(value) + std::cos(j * 0.01);
      return value;
    };
    for (std::size_t i = 0; i < serial.size(); ++i) serial[i] = calculate(i);
    for (int frame = 0; frame < 100; ++frame)
    {
      pool.run(parallel.size(), [&](std::size_t i) { parallel[i] = calculate(i); });
      if (parallel != serial) throw std::runtime_error("Serial/parallel results differ");
    }
    std::set<std::thread::id> threads;
    std::mutex guard;
    pool.run(100, [&](std::size_t)
    {
      { std::lock_guard<std::mutex> lock(guard); threads.insert(std::this_thread::get_id()); }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    if (threads.size() < 2 || threads.size() > 5) throw std::runtime_error("Work was not bounded and parallel");
    std::vector<std::atomic<int>> visits(257);
    pool.run(visits.size(), [&](std::size_t i) { ++visits[i]; });
    for (auto& visitsForJob : visits) if (visitsForJob != 1) throw std::runtime_error("Missed or duplicate job");
    bool caught = false;
    try { pool.run(100, [](std::size_t i) { if (i == 21) throw std::runtime_error("expected worker exception"); }); }
    catch (std::runtime_error const&) { caught = true; }
    if (!caught) throw std::runtime_error("Worker exception lost");
    pool.run(parallel.size(), [&](std::size_t i) { parallel[i] = calculate(i); });
    if (parallel != serial) throw std::runtime_error("Pool did not recover after exception");
    pool.run(0, [](std::size_t) { throw std::runtime_error("Empty job executed"); });
    Noggit::FrameWorkers inlineOnly(0);
    inlineOnly.run(parallel.size(), [&](std::size_t i) { parallel[i] = calculate(i); });
    if (parallel != serial) throw std::runtime_error("Serial fallback differs");
    std::cout << "PASS bounded parallel execution, exact-once jobs, deterministic results, repeated frames, exception recovery, empty and serial paths\n";
    return 0;
  }
  catch (std::exception const& e) { std::cerr << e.what() << '\n'; return 1; }
}

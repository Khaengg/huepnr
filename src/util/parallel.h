// HuePnR - minimal fork/join helpers on std::thread.
#pragma once
#include <atomic>
#include <functional>
#include <thread>
#include <vector>

namespace hue {

int threadCount();          // threads used by parallel loops
void setThreadCount(int n);  // 0 = all cores

// Runs fn(begin, end, threadIndex) on contiguous chunks of [0, n).
void parallelChunks(int n, const std::function<void(int, int, int)>& fn, int minPerThread = 256);
// Runs fn(i, threadIndex) with dynamic scheduling.
void parallelDynamic(int n, const std::function<void(int, int)>& fn, int grain = 1);

}  // namespace hue

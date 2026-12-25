#include "util/parallel.h"

#include <condition_variable>
#include <mutex>

namespace hue {

static int g_threads = 0;

int threadCount() {
  if (g_threads <= 0) {
    int hw = (int)std::thread::hardware_concurrency();
    g_threads = hw > 0 ? std::min(hw, 32) : 1;
  }
  return g_threads;
}
void setThreadCount(int n) { g_threads = n; }

namespace {
// A small persistent pool, so that short loops do not pay for thread creation.
class Pool {
 public:
  static Pool& get() { static Pool p; return p; }
  void run(int workers, const std::function<void(int)>& job) {
    if (workers <= 1) { job(0); return; }
    std::unique_lock<std::mutex> lk(mu_);
    while ((int)th_.size() < workers - 1) {
      int id = (int)th_.size() + 1;
      th_.emplace_back([this, id] { loop(id); });
    }
    job_ = &job;
    want_ = workers;
    left_ = workers - 1;
    gen_++;
    cv_.notify_all();
    lk.unlock();
    job(0);
    lk.lock();
    done_.wait(lk, [this] { return left_ == 0; });
    job_ = nullptr;
  }
  ~Pool() {
    { std::lock_guard<std::mutex> lk(mu_); stop_ = true; cv_.notify_all(); }
    for (auto& t : th_) t.join();
  }

 private:
  void loop(int id) {
    unsigned long seen = 0;
    std::unique_lock<std::mutex> lk(mu_);
    for (;;) {
      cv_.wait(lk, [&] { return stop_ || (gen_ != seen && job_ != nullptr); });
      if (stop_) return;
      seen = gen_;
      if (id >= want_) continue;
      const std::function<void(int)>* j = job_;
      lk.unlock();
      (*j)(id);
      lk.lock();
      if (--left_ == 0) done_.notify_all();
    }
  }
  std::vector<std::thread> th_;
  std::mutex mu_;
  std::condition_variable cv_, done_;
  const std::function<void(int)>* job_ = nullptr;
  int want_ = 0, left_ = 0;
  unsigned long gen_ = 0;
  bool stop_ = false;
};
thread_local bool g_inPool = false;
}  // namespace

void parallelChunks(int n, const std::function<void(int, int, int)>& fn, int minPerThread) {
  if (n <= 0) return;
  int t = std::min(threadCount(), std::max(1, n / std::max(1, minPerThread)));
  if (t <= 1 || g_inPool) { fn(0, n, 0); return; }
  Pool::get().run(t, [&](int id) {
    g_inPool = true;
    int b = (int)((int64_t)n * id / t), e = (int)((int64_t)n * (id + 1) / t);
    fn(b, e, id);
    g_inPool = false;
  });
}

void parallelDynamic(int n, const std::function<void(int, int)>& fn, int grain) {
  if (n <= 0) return;
  int t = std::min(threadCount(), std::max(1, (n + grain - 1) / grain));
  if (t <= 1 || g_inPool) {
    for (int i = 0; i < n; i++) fn(i, 0);
    return;
  }
  std::atomic<int> next(0);
  Pool::get().run(t, [&](int id) {
    g_inPool = true;
    for (;;) {
      int b = next.fetch_add(grain);
      if (b >= n) break;
      int e = std::min(n, b + grain);
      for (int i = b; i < e; i++) fn(i, id);
    }
    g_inPool = false;
  });
}

void parallelBlocks(int n, const std::function<void(int, int, int)>& fn, int minPerBlock) {
  if (n <= 0) return;
  const int k = std::min(kBlocks, std::max(1, n / std::max(1, minPerBlock)));
  parallelDynamic(k, [&](int i, int) { fn((int)((int64_t)n * i / k), (int)((int64_t)n * (i + 1) / k), i); });
}

}  // namespace hue

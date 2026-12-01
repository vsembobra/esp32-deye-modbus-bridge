#include "Jobs.h"

#include <deque>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace jobs {

std::function<void(const String&, const Result&)> onDone;

namespace {

constexpr size_t MAX_QUEUED = 16;
constexpr size_t MAX_FINISHED = 16;

struct Job {
  String id;
  Work work;
};

struct Finished {
  String id;
  Result result;
};

SemaphoreHandle_t mutex = nullptr;
SemaphoreHandle_t pending = nullptr;  // counts queued jobs
std::deque<Job> queue;
std::deque<Finished> finished;
String running;

void worker(void*) {
  esp_task_wdt_add(nullptr);
  for (;;) {
    esp_task_wdt_reset();
    if (xSemaphoreTake(pending, pdMS_TO_TICKS(1000)) != pdTRUE) continue;
    Job job;
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (!queue.empty()) {
      job = std::move(queue.front());
      queue.pop_front();
      running = job.id;
    }
    xSemaphoreGive(mutex);
    if (!job.work) continue;

    Result result;
    job.work(result);
    esp_task_wdt_reset();

    xSemaphoreTake(mutex, portMAX_DELAY);
    running = "";
    if (job.id.length()) {
      finished.push_back({job.id, result});
      while (finished.size() > MAX_FINISHED) finished.pop_front();
    }
    xSemaphoreGive(mutex);
    if (job.id.length() && onDone) onDone(job.id, result);
  }
}

}  // namespace

bool begin() {
  mutex = xSemaphoreCreateMutex();
  pending = xSemaphoreCreateCounting(MAX_QUEUED, 0);
  // Relay HTTP and Modbus writes need a deeper stack than a timer callback.
  return xTaskCreatePinnedToCore(worker, "worker", 8192, nullptr, 1, nullptr, 1) == pdPASS;
}

bool submit(const String& id, Work work) {
  if (!mutex) return false;
  xSemaphoreTake(mutex, portMAX_DELAY);
  bool accepted = queue.size() < MAX_QUEUED;
  if (accepted) queue.push_back({id, std::move(work)});
  xSemaphoreGive(mutex);
  if (accepted) xSemaphoreGive(pending);
  return accepted;
}

Status status(const String& id, Result& out) {
  if (!mutex || !id.length()) return Status::Unknown;
  Status result = Status::Unknown;
  xSemaphoreTake(mutex, portMAX_DELAY);
  if (running == id) {
    result = Status::Running;
  } else {
    for (const auto& job : queue)
      if (job.id == id) result = Status::Queued;
    for (const auto& done : finished) {
      if (done.id == id) {
        out = done.result;
        result = Status::Done;
      }
    }
  }
  xSemaphoreGive(mutex);
  return result;
}

}  // namespace jobs

#include "graphics/map/TileLoader.h"
#include "util/ILog.h"

#include <cstring>

// ─── Platform-specific thread spawn ──────────────────────────────────────────

#ifdef ARDUINO_ARCH_ESP32
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#ifdef ELECROW_ThinkNode_M9
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#endif

static constexpr uint32_t WORKER_EXIT_TIMEOUT_MS = 10000; // wait for worker to exit before queues die

void AsyncTileLoader::workerTask(void *arg)
{
    AsyncTileLoader *self = static_cast<AsyncTileLoader *>(arg);
    self->workerLoop();
    self->exited_ = true;
#ifdef ELECROW_ThinkNode_M9
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void AsyncTileLoader::start(ITileService *service)
{
    if (running_)
        return;
    service_ = service;
    requestQueue_.reset();
    resultQueue_.reset();
    running_ = true;
    exited_ = false;
    // Pin to core 0; LVGL runs on core 1. HTTPS + PNG decode has a materially
    // deeper stack than storage-only loads on the M9, so reserve headroom there.
#ifdef ELECROW_ThinkNode_M9
    constexpr uint32_t TILE_LOADER_STACK_SIZE = 12288;
#else
    constexpr uint32_t TILE_LOADER_STACK_SIZE = 8192;
#endif
#ifdef ELECROW_ThinkNode_M9
    BaseType_t rc = xTaskCreatePinnedToCoreWithCaps(workerTask, "tileLoader", TILE_LOADER_STACK_SIZE, this, 1, &taskHandle_, 0,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    BaseType_t rc = xTaskCreatePinnedToCore(workerTask, "tileLoader", TILE_LOADER_STACK_SIZE, this, 1, &taskHandle_, 0);
#endif
    if (rc != pdPASS) {
        ILOG_ERROR("Failed to create async tileLoader task");
        running_ = false;
        taskHandle_ = nullptr;
#ifdef ELECROW_ThinkNode_M9
        nextStartAttempt_ = lv_tick_get() + 10000;
#endif
    }
}

void AsyncTileLoader::stop()
{
    if (!running_)
        return;
    running_ = false;
    requestQueue_.stop(); // wake blocked pop() so workerLoop() exits
    resultQueue_.stop(); // wake a worker blocked on a full completed-result queue
    // block until worker has left loadRaw() — queues must not be destroyed first
    uint32_t waitedMs = 0;
    while (!exited_) {
        vTaskDelay(pdMS_TO_TICKS(10));
        waitedMs += 10;
        if (waitedMs == WORKER_EXIT_TIMEOUT_MS)
            ILOG_WARN("tileLoader worker slow to exit (%u ms), still waiting", (unsigned)waitedMs);
    }
    taskHandle_ = nullptr;
}

#else // Portduino / Linux

#include <thread>

void AsyncTileLoader::start(ITileService *service)
{
    if (running_)
        return;
    service_ = service;
    requestQueue_.reset();
    resultQueue_.reset();
    running_ = true;
    thread_ = std::thread(&AsyncTileLoader::workerLoop, this);
}

void AsyncTileLoader::stop()
{
    if (!running_)
        return;
    running_ = false;
    requestQueue_.stop();
    resultQueue_.stop();
    if (thread_.joinable())
        thread_.join();
}
#endif

// ─── UI-task API ─────────────────────────────────────────────────────────────

bool AsyncTileLoader::enqueue(uint32_t hash, uint32_t generation, const char *filename)
{
#ifdef ELECROW_ThinkNode_M9
    // A temporary allocation failure must not leave the map permanently inert.
    if (!running_ && service_ && static_cast<int32_t>(lv_tick_get() - nextStartAttempt_) >= 0)
        start(service_);
#endif
    if (!filename || !running_)
        return false;
    Request req;
    req.hash = hash;
    req.generation = generation;
    strncpy(req.filename, filename, IMG_PATH_LEN - 1);
    req.filename[IMG_PATH_LEN - 1] = '\0';
    return requestQueue_.tryPush(req);
}

void AsyncTileLoader::drainResults(std::function<void(Result &)> consumer)
{
    Result result;
    while (resultQueue_.pop(result))
        consumer(result);
}

void AsyncTileLoader::flushQueues()
{
    requestQueue_.clear();
    Result stale;
    while (resultQueue_.pop(stale)) {
        if (stale.img_dsc) {
            if (stale.img_dsc->data)
                lv_free((void *)stale.img_dsc->data);
            lv_free(stale.img_dsc);
        }
    }
}

// ─── Background worker ───────────────────────────────────────────────────────

void AsyncTileLoader::workerLoop()
{
    while (running_) {
        Request req;
        if (!requestQueue_.pop(req, 200)) // blocks up to 200 ms, then re-checks running_
            continue;
        if (!service_)
            continue;

        lv_image_dsc_t *img_dsc = service_->loadRaw(req.filename);
        Result result{req.hash, req.generation, img_dsc};
        if (!resultQueue_.push(result) && img_dsc) {
            if (img_dsc->data)
                lv_free((void *)img_dsc->data);
            lv_free(img_dsc);
        }
    }
}

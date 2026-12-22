#pragma once
#include "messages.h"
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace ct::ui {
class Presentation {
    std::mutex mutex_;
    std::condition_variable ready_;
    std::vector<Command> commands_;
    std::vector<Event> events_;
    std::optional<std::pair<Controls, size_t>> controls_;
    std::optional<std::pair<BodyPose, size_t>> pose_;
    bool closed_ = false, idle_wait_ = false, waiting_for_pose_ = false;

    template <class T> void push(std::vector<T> &queue, T value) {
        if (queue.size() == 128) {
            closed_ = true;
            ready_.notify_one();
            throw std::runtime_error("Controller Utils UI queue overflow");
        }
        queue.push_back(std::move(value));
    }

  public:
    void send(Command command) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_)
            return;
        if (const auto input = std::get_if<Controls>(&command)) {
            controls_.emplace(*input, commands_.size());
            return;
        }
        if (const auto pose = std::get_if<BodyPose>(&command)) {
            pose_.emplace(*pose, commands_.size());
            if (waiting_for_pose_)
                ready_.notify_one();
        } else {
            push(commands_, std::move(command));
            if (idle_wait_)
                ready_.notify_one();
        }
    }
    void emit(Event event) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!closed_)
            push(events_, std::move(event));
    }
    void commands(std::vector<Command> &result) {
        result.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        result.swap(commands_);
        // The latest sample retains its order relative to discrete operations such as Hide.
        if (controls_ && pose_ && controls_->second > pose_->second)
            ++controls_->second;
        if (pose_)
            result.insert(result.begin() + pose_->second, pose_->first);
        if (controls_)
            result.insert(result.begin() + controls_->second, controls_->first);
        controls_.reset();
        pose_.reset();
    }
    void events(std::vector<Event> &result) {
        result.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        result.swap(events_);
    }
    bool running() {
        std::lock_guard<std::mutex> lock(mutex_);
        return !closed_;
    }
    void wait_until(std::chrono::steady_clock::time_point deadline, bool idle,
                    bool waiting_for_pose = false) {
        std::unique_lock<std::mutex> lock(mutex_);
        idle_wait_ = idle;
        waiting_for_pose_ = idle && waiting_for_pose;
        ready_.wait_until(lock, deadline, [&] {
            return closed_ || (idle_wait_ && !commands_.empty()) || (waiting_for_pose_ && pose_);
        });
        idle_wait_ = waiting_for_pose_ = false;
    }
    void close() {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        ready_.notify_one();
    }
};
} // namespace ct::ui

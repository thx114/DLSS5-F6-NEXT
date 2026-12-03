// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <utility>

namespace PrivateGraphics
{
// Covers only synchronous calls made on behalf of an F6-owned graphics runtime.
// It is not an object identity and must not be used to classify another thread.
inline thread_local bool active = false;

class Scope final
{
  public:
    Scope() noexcept : previous_(active) { active = true; }
    ~Scope() { active = previous_; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

  private:
    bool previous_;
};

inline bool Active() noexcept { return active; }

class DescriptorMirror final
{
  public:
    DescriptorMirror() noexcept : previous_(std::exchange(current_, this)) {}
    ~DescriptorMirror() { current_ = previous_; }
    DescriptorMirror(const DescriptorMirror&) = delete;
    DescriptorMirror& operator=(const DescriptorMirror&) = delete;

    static bool Active() noexcept { return current_ != nullptr; }
    static void ObserveHeapBypass(const void* description) noexcept
    {
        if (current_ && description && description == current_->description_) current_->heapBypassed_ = true;
    }
    void BeginHeapCreation(const void* description) noexcept { description_ = description; heapBypassed_ = false; }
    bool EndHeapCreation() noexcept { description_ = nullptr; return heapBypassed_; }

  private:
    inline static thread_local DescriptorMirror* current_ = nullptr;
    Scope scope_;
    DescriptorMirror* previous_;
    const void* description_ = nullptr;
    bool heapBypassed_ = false;
};

template <class F> decltype(auto) Invoke(F&& operation)
{
    Scope scope;
    return std::forward<F>(operation)();
}
}

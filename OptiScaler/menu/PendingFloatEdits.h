#pragma once
#include <functional>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace MenuEdits
{
// Key by persistent settings rather than translated IDs. Hide/teardown may flush
// from another thread; move callbacks out of the state lock before committing.
// Resource-changing controls can preview without rebuilding on every key.
class PendingFloats final
{
    struct Edit { float value; std::function<void(float)> commit; };
    std::unordered_map<const void*, Edit> edits_;
    mutable std::mutex mutex_;
public:
    bool Contains(const void* setting) const { std::scoped_lock lock(mutex_); return edits_.contains(setting); }
    float Value(const void* setting, float fallback) const
    { std::scoped_lock lock(mutex_); const auto it=edits_.find(setting); return it==edits_.end()?fallback:it->second.value; }
    template<class Commit> void Stage(const void* setting, float value, Commit&& commit)
    { std::scoped_lock lock(mutex_); edits_.insert_or_assign(setting, Edit{value, std::forward<Commit>(commit)}); }
    bool Commit(const void* setting)
    {
        decltype(edits_)::node_type node;
        { std::scoped_lock lock(mutex_); node=edits_.extract(setting); }
        if (node.empty()) return false;
        auto& edit=node.mapped(); edit.commit(edit.value); return true;
    }
    void CommitAll()
    {
        decltype(edits_) edits;
        { std::scoped_lock lock(mutex_); edits=std::exchange(edits_, {}); }
        for (auto& [setting, edit]:edits) edit.commit(edit.value);
    }
    void Discard(const void* setting) { std::scoped_lock lock(mutex_); edits_.erase(setting); }
};
}

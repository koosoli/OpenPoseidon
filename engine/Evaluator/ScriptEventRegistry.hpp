#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace Poseidon
{
// Owned by one GameState, accessed only on its script thread.
class ScriptEventRegistry
{
    struct Handler
    {
        int id;
        std::string name;
        std::string code;
    };
    std::vector<Handler> handlers;
    int nextId = 0;
    int depth = 0;

  public:
    static bool ValidName(const std::string& name)
    {
        if (name.empty() || name.size() > 128)
            return false;
        for (unsigned char c : name)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
                return false;
        return true;
    }
    int Add(const std::string& name, const std::string& code)
    {
        // IDs must round-trip exactly through the evaluator's float scalars.
        if (!ValidName(name) || code.empty() || code.size() > 65536 || handlers.size() >= 4096 || nextId >= 16777216)
            return -1;
        const int id = nextId++;
        handlers.push_back({id, name, code});
        return id;
    }
    bool Remove(const std::string& name, int id)
    {
        auto it = std::find_if(handlers.begin(), handlers.end(),
                               [&](const Handler& h) { return h.id == id && h.name == name; });
        if (it == handlers.end())
            return false;
        handlers.erase(it);
        return true;
    }
    // Do not reuse IDs: an old handle must never remove a new subscription.
    void Clear() { handlers.clear(); }
    template <class Execute>
    bool Dispatch(const std::string& name, Execute execute)
    {
        if (!ValidName(name) || depth >= 16)
            return false;
        struct Guard
        {
            int& depth;
            Guard(int& d) : depth(d) { ++depth; }
            ~Guard() { --depth; }
        } guard(depth);
        std::vector<int> ids;
        for (const auto& h : handlers)
            if (h.name == name)
                ids.push_back(h.id);
        for (int id : ids)
        {
            auto it = std::find_if(handlers.begin(), handlers.end(), [&](const Handler& h) { return h.id == id; });
            if (it == handlers.end())
                continue;
            // A callback may remove itself, clear the registry, or reallocate it.
            const std::string code = it->code;
            execute(code, id);
        }
        return true;
    }
};
} // namespace Poseidon

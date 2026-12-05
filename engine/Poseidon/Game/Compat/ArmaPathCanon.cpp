// SPDX-License-Identifier: GPL-3.0-or-later
// MENU-SWITCH-PATHS: see ArmaPathCanon.hpp. Standard library only (no engine headers) on purpose.

#include <Poseidon/Game/Compat/ArmaPathCanon.hpp>

#include <algorithm>

namespace Poseidon::Compat
{
namespace
{
char LowerSlash(char c)
{
    if (c == '/')
        return '\\';
    if (c >= 'A' && c <= 'Z')
        return static_cast<char>(c - 'A' + 'a');
    return c;
}

std::size_t LeadingSeparators(std::string_view path)
{
    std::size_t i = 0;
    while (i < path.size() && (path[i] == '\\' || path[i] == '/'))
        ++i;
    return i;
}

bool IsDrivePath(std::string_view path)
{
    return path.size() >= 2 && path[1] == ':';
}
} // namespace

std::string NormalizeArmaPath(std::string_view path)
{
    path.remove_prefix(LeadingSeparators(path));
    std::string out;
    out.reserve(path.size());
    for (char c : path)
        out.push_back(LowerSlash(c));
    return out;
}

void ArmaPrefixDirectory::Add(ArmaGame game, std::string_view prefix)
{
    std::string norm = NormalizeArmaPath(prefix);
    while (!norm.empty() && norm.back() == '\\')
        norm.pop_back();
    if (norm.empty())
        return;
    norm.push_back('\\');
    auto& list = _prefixes[Index(game)];
    if (std::find(list.begin(), list.end(), norm) == list.end())
        list.push_back(std::move(norm));
}

void ArmaPrefixDirectory::Clear()
{
    for (auto& list : _prefixes)
        list.clear();
}

std::string_view ArmaPrefixDirectory::Match(ArmaGame game, std::string_view path) const
{
    const std::string norm = NormalizeArmaPath(path);
    std::string_view best;
    for (const std::string& prefix : _prefixes[Index(game)])
    {
        if (prefix.size() > best.size() && norm.size() >= prefix.size() && norm.compare(0, prefix.size(), prefix) == 0)
            best = prefix;
    }
    return best;
}

unsigned ArmaPrefixDirectory::GamesFor(std::string_view path) const
{
    unsigned mask = 0;
    for (int g = 0; g < kArmaGameCount; ++g)
    {
        if (Has(static_cast<ArmaGame>(g), path))
            mask |= 1u << g;
    }
    return mask;
}

std::vector<std::string> ArmaPrefixDirectory::SharedPrefixes(ArmaGame a, ArmaGame b) const
{
    std::vector<std::string> out;
    const auto& listB = _prefixes[Index(b)];
    for (const std::string& prefix : _prefixes[Index(a)])
    {
        if (std::find(listB.begin(), listB.end(), prefix) != listB.end())
            out.push_back(prefix.substr(0, prefix.size() - 1));
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool IsGameRootedPath(std::string_view path)
{
    const std::string norm = NormalizeArmaPath(path);
    for (ArmaGame game : {ArmaGame::Arma1, ArmaGame::Arma2})
    {
        const std::string_view root = ArmaGameRootPrefix(game);
        if (norm.size() > root.size() && norm.compare(0, root.size(), root) == 0 && norm[root.size()] == '\\')
            return true;
    }
    return false;
}

std::string CanonicalArmaPath(std::string_view path, ArmaGame game, const ArmaPrefixDirectory& directory,
                              ArmaPathStats* stats)
{
    const std::string_view root = ArmaGameRootPrefix(game);
    if (root.empty() || path.empty() || IsDrivePath(path) || IsGameRootedPath(path))
        return std::string(path);

    if (!directory.Has(game, path))
    {
        if (stats)
            stats->fallbacks.fetch_add(1, std::memory_order_relaxed);
        return std::string(path);
    }

    const std::size_t lead = LeadingSeparators(path);
    std::string out;
    out.reserve(path.size() + root.size() + 2);
    if (lead > 0)
        out.push_back('\\');
    out.append(root);
    out.push_back('\\');
    for (char c : path.substr(lead))
        out.push_back(c == '/' ? '\\' : c);
    if (stats)
        stats->rooted.fetch_add(1, std::memory_order_relaxed);
    return out;
}

} // namespace Poseidon::Compat

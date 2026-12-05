#pragma once
// The texts of the mission editor screen and its windows. The fork keeps them in its own data
// (a stringtable we do not ship), so each key has an English text built in here; a stringtable
// that defines the key (a translation mod) wins.

#include <string>

namespace Poseidon::EditorStrings
{
struct Entry
{
    const char* key;
    const char* text;
};
//! the stringtable's text of `key`, else the built-in English, else the key itself
std::string Get(const char* key);
//! printf over Get(key)
std::string Format(const char* key, ...);

// the built-in tables (each ends with {nullptr, nullptr})
extern const Entry kScreenStrings[];
extern const Entry kUnitWindowStrings[];
} // namespace Poseidon::EditorStrings

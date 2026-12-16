/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

// Android system properties through the NDK's libc interface.

#ifndef MELONDS_NANO_PROPS_H
#define MELONDS_NANO_PROPS_H

#include <stdlib.h>
#include <string>
#include <sys/system_properties.h>

namespace MelonNano
{

inline std::string GetProp(const std::string& name, const std::string& def = "")
{
    const prop_info* pi = __system_property_find(name.c_str());
    if (!pi)
        return def;
    std::string out;
    __system_property_read_callback(pi,
        [](void* cookie, const char*, const char* value, uint32_t)
        {
            *static_cast<std::string*>(cookie) = value ? value : "";
        }, &out);
    return out.empty() ? def : out;
}

inline int GetPropInt(const std::string& name, int def)
{
    std::string v = GetProp(name);
    if (v.empty())
        return def;
    return atoi(v.c_str());
}

inline bool GetPropBool(const std::string& name, bool def)
{
    std::string v = GetProp(name);
    if (v.empty())
        return def;
    return v == "1" || v == "true" || v == "y" || v == "yes" || v == "on";
}

inline void SetProp(const std::string& name, const std::string& value)
{
    __system_property_set(name.c_str(), value.c_str());
}

}

#endif // MELONDS_NANO_PROPS_H

#pragma once

#include "mirage/api.h"
#include "runtime/mods/mods.h"

namespace mirage::repl
{
    // Game thread. The in-game and external clients share this session.
    mods::EvalResult Evaluate(const std::string& code);

    void Close();

    bool ReadProperty(MirageObject* object, const char* path, MirageValue* value);

    bool WriteProperty(MirageObject* object, const char* path, const MirageValue* value);
}

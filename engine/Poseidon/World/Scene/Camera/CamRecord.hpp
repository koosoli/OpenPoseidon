#pragma once
// The camera recorder (debug-tool idea 18, 24 Nov 2026) - see CamRecord.cpp.
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <string>

namespace Poseidon
{
//! append a view to <game>\_mw\camrec.txt as a ready test step (on the steps' "cam") and as SQS lines; world
//! positions in, heights over the ground out. -> the step's JSON line
std::string CamRecordWrite(const char* label, Vector3Par pos, Vector3Par target, float fov);
} // namespace Poseidon

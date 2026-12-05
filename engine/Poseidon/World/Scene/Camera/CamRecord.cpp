// The camera recorder (Claude, 24 Nov 2026; debug-tool idea 18 of the ofp-knowledge list - Dec "Go").
//
// The community's intros hold blocks headed ";=== 21:30:31" and then camSetTarget / camSetPos / camSetFOV /
// camCommit: what the stock camera tool (camera.sqs, CameraVehicle - its fire button) put on the clipboard. Our test
// photos were placed by trial runs instead. Now each recorded view is also appended to <game>\_mw\camrec.txt as
//   - a test step for mw-test-steps.ps1, on the steps' own camera variable "cam":
//       {"t": 0, "exec": "cam camSetPos [x, z, h]; cam camSetTarget [x, z, h]; cam camSetFov f; cam camCommit 0"}
//   - and the same as SQS lines,
// heights over the ground, as camSetPos takes them. From the camera tool's fire button (its own lines go to the
// clipboard as before), or from the view on screen now: triCamRecord "label" (any camera - a mission's, diag_camera's,
// the player's own).

#include <Poseidon/World/Scene/Camera/CamRecord.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Core/Global.hpp>
#include <cstdio>
#include <ctime>

namespace Poseidon
{

std::string CamRecordWrite(const char* label, Vector3Par pos, Vector3Par target, float fov)
{
    const float pg = GLandscape ? GLandscape->SurfaceYAboveWater(pos.X(), pos.Z()) : 0.0f;
    const float tg = GLandscape ? GLandscape->SurfaceYAboveWater(target.X(), target.Z()) : 0.0f;
    char step[512];
    snprintf(step, sizeof(step),
             "{\"t\": 0, \"exec\": \"cam camSetPos [%.2f, %.2f, %.2f]; cam camSetTarget [%.2f, %.2f, %.2f]; "
             "cam camSetFov %.3f; cam camCommit 0\"}",
             pos.X(), pos.Z(), pos.Y() - pg, target.X(), target.Z(), target.Y() - tg, fov);
    if (FILE* f = fopen("_mw/camrec.txt", "a"))
    {
        time_t tb;
        time(&tb);
        const struct tm* lt = localtime(&tb);
        fprintf(f, "// %s  (mission %.2f s, %02d:%02d:%02d)%c", label && *label ? label : "view", Glob.time.toFloat(),
                lt ? lt->tm_hour : 0, lt ? lt->tm_min : 0, lt ? lt->tm_sec : 0, 10);
        fprintf(f, "%s,%c", step, 10);
        fprintf(f, "; cam camSetPos [%.2f,%.2f,%.2f]; cam camSetTarget [%.2f,%.2f,%.2f]; cam camSetFOV %.3f; "
                   "cam camCommit 0%c%c",
                pos.X(), pos.Z(), pos.Y() - pg, target.X(), target.Z(), target.Y() - tg, fov, 10, 10);
        fclose(f);
    }
    return step;
}

} // namespace Poseidon

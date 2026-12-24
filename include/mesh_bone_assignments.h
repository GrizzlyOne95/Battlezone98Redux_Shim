// mesh_bone_assignments.h -- installer for src/patches/mesh_bone_assignments.cpp.
#pragma once

namespace BZROpenShim
{
    namespace Hooks
    {
        // Safe to call again until it succeeds; does nothing before OgreMain
        // is loaded.
        void InstallMeshBoneAssignmentFixIfPossible();
    }
}

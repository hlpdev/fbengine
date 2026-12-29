// Each struct the scene's shaders read through an address, laid out as `reinterpret` takes it: a row
// each, which buffer_tests.cpp reads, and which has a row for each At<T> of scene.slang's.
#define FBE_READS_UINTS
#include "scene.slang"
#include "layouts.inc.slang"

[shader("fragment")]
float4 layoutFragment(float4 position : SV_Position) : SV_Target
{
    const uint word = uint(position.x);
    const uint64_t at = push.camera.address;
    switch (uint(position.y))
    {
    case 0: return layoutOf<Camera>(at, word);
    case 1: return layoutOf<Draw>(at, word);
    case 2: return layoutOf<Material>(at, word);
    case 3: return layoutOf<Light>(at, word);
    case 4: return layoutOf<Cluster>(at, word);
    case 5: return layoutOf<Shadow>(at, word);
    case 6: return layoutOf<Previous>(at, word);
    case 7: return layoutOf<Instance>(at, word);
    case 8: return layoutOf<Particle>(at, word);
    case 9: return layoutOf<Emitter>(at, word);
    case 10: return layoutOf<Vertex>(at, word);
    case 11: return layoutOf<Joints>(at, word);
    case 12: return layoutOf<Tangent>(at, word);
    case 13: return layoutOf<TargetVertex>(at, word);
    case 14: return layoutOf<DrawnTarget>(at, word);
    case 15: return layoutOf<float4x4>(at, word);
    default: return layoutOf<uint>(at, word);
    }
}

// The struct the canvas reads through an address, as layouts.slang has the scene's.
#define FBE_READS_UINTS
#include "canvas.slang"
#include "layouts.inc.slang"

[shader("fragment")]
float4 layoutFragment(float4 position : SV_Position) : SV_Target
{
    return layoutOf<Quad>(canvas.quads.address, uint(position.x));
}

// Whether a struct read as uints is what's in memory, as a pointer to it reads it, for layouts.slang
// and canvas_layouts.slang, which draw a row for each struct and a pixel for each of its words.

#ifndef FBE_READS_UINTS
#error "this is of what reads uints"
#endif

// A word of the second T of the list at `address`, so a T's size is looked at too: whether it has
// that word; whether, read as uints and put together, it's what a pointer to a T reads there; and
// whether that's what's in memory, in its order. The memory's words are each a different number, so
// one member in another's place isn't the same.
float4 layoutOf<T>(uint64_t address, uint word)
{
    const uint count = sizeof(T) / 4;
    if (word >= count)
    {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const uint there = ((uint*)address)[count + word];
    const At<T> list = { address };
    const uint byUints[sizeof(T) / 4] = reinterpret<uint[sizeof(T) / 4]>(list[1]);
    const uint byPointer[sizeof(T) / 4] = reinterpret<uint[sizeof(T) / 4]>(((T*)address)[1]);
    return float4(1.0, byUints[word] == byPointer[word] ? 1.0 : 0.0, byPointer[word] == there ? 1.0 : 0.0, 1.0);
}

[shader("vertex")]
float4 layoutVertex(uint index : SV_VulkanVertexID) : SV_Position
{
    return float4((float2(float((index << 1) & 2), float(index & 2)) * 2.0) - 1.0, 0.0, 1.0);
}

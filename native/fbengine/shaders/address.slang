// How a shader reads what it's given the address of. `At<T>` is where one T is, or a list of them:
// `list[index]` is one of a list, and `OF(one).member` a member of what's there alone.
//
// It's a pointer, unless FBE_READS_UINTS is defined, as it is for the second module that scene.slang,
// canvas.slang, and a game's own shader each compile to, which only Intel's Windows driver is given
// (gpu/shader.hpp). That driver crashes compiling the first, wherever its pointers to structs are,
// and why isn't known, only what doesn't: an address that's a number, read as uints and nothing else,
// which are put together into what's there. So nothing here or in what includes it has a pointer of
// its own, and tools/check_spirv.py looks.
#ifdef FBE_READS_UINTS

struct At<T>
{
    uint64_t address;

    __subscript(uint index) -> T
    {
        get { return itemOf(this, index); }
    }
};

// A T has to be laid out as `reinterpret` takes it, each member right after the last, or at the next
// 8 bytes for an address, which tests/gpu's layouts.slang checks of each there is.
T itemOf<T>(At<T> list, uint index)
{
    uint* from = (uint*)(list.address + uint64_t(index) * uint64_t(sizeof(T)));
    uint words[sizeof(T) / 4];
    [ForceUnroll]
    for (uint i = 0; i < sizeof(T) / 4; ++i)
    {
        words[i] = from[i];
    }
    return reinterpret<T>(words);
}

#define OF(one) one[0]

#else

typealias At<T> = T*;

#define OF(one) one

#endif

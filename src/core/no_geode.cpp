// Holds nothing. It stops the build when core can see Geode or the game, because Geode adds its headers to every file of a
// mod by itself, and nobody would notice until a test on Ubuntu or the version for Windows does not compile.
#include "core/common.hpp"

#ifdef GEODE_MOD_ID
#error "core is built as part of the mod, where every file sees Geode"
#endif

namespace cocos2d {
struct CCPoint;
}

namespace gdr {

template <class T>
concept Known = requires { sizeof(T); };
static_assert(!Known<cocos2d::CCPoint>, "core sees the game's headers");

}  // namespace gdr

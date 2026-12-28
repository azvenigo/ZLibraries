#include "GoogleCDC.h"

namespace
{
    static const uint64_t GOOGLE_GEAR[256] =
    {
        0x0f65b17a8ff4f1a1ull, 0x1a2b3c4d5e6f7801ull, 0x9e3779b185ebca87ull, 0xc2b2ae3d27d4eb4full,
        0x165667b19e3779f9ull, 0x85ebca77c2b2ae63ull, 0x27d4eb2f165667c5ull, 0x94d049bb133111ebull,
        0xd6e8feb86659fd93ull, 0xa5a3564e27f8862full, 0x9e6c63d0676a9a99ull, 0xb5297a4d7c159d1bull,
        0x68e31da4b529b4fdull, 0x1b56c4e9a7f321d7ull, 0xe7037ed1a0b428dbull, 0x4f74430c22a54005ull,

        0x299f31d0a4093822ull, 0x78c492d81b46c3a5ull, 0xc1d1f9a7e8b823cfull, 0x3af2d4e19c6b5a77ull,
        0x8d12e6a93fb74cc1ull, 0x5a6d3e2f1c0b9a88ull, 0xf13c6a9bd24e7f35ull, 0x6ce7d2914ab53f90ull,
        0x13f4a86c9b72de15ull, 0xa8473d19e6c25fb2ull, 0x74291eb6c3df80adull, 0x2de5b47091ac63e9ull,
        0x97c13af84de62b44ull, 0x4bc7d12ea9856f31ull, 0xe1a94cf76b20d58eull, 0x36fd85b2194ca773ull,

        0x65d3491a2f8be6d1ull, 0xb8a62e7d4c1395faull, 0x0c9e7af154d23bb6ull, 0xf7d81b6349ae205cull,
        0x2a46c9fb85d17e03ull, 0x81e5da2c73b94f68ull, 0xdc3f1857a6e24ab9ull, 0x57a91c6de3f80214ull,
        0x14e2b75cf98a436dull, 0xa93bd46e105fc8f2ull, 0x7f26e1a4d35b90c7ull, 0x31dc8fb2976ae51bull,
        0xcee1497ab42fd608ull, 0x489c26d3e17b5af4ull, 0xf2581ab96dc34e21ull, 0x6ba3d7048f19c8deull,

        0x1de94b7ac65320f8ull, 0x84c2761fd93ab54dull, 0xd13f8ca46275e09bull, 0x5e7ab1234fdc6982ull,
        0x0a36d9f185b24ce7ull, 0xb4ed27c9631fa058ull, 0x7381ca5e2db46f11ull, 0xe69514ab8fc23ddcull,
        0x2f8bc64175d309a6ull, 0x9ad72e0cb864f153ull, 0x41c3f79a2e5b84d0ull, 0xfc185e6db9732ac9ull,
        0x68d41ab35cfe9074ull, 0x17ae53c9f24d618full, 0x8c72d146ab30f5e2ull, 0xd9e6bc7a154f82b7ull,

        0x52f18d6ce39ab407ull, 0x0e7cb1594ad62fdaull, 0xb9a435d27f80e613ull, 0x64d2e9ab13fc75bdull,
        0xf36b0c4d98521768ull, 0x29d84fa6c1eb903eull, 0x95c713e84ab62dd1ull, 0x4a1e7cb395d408afull,
        0xe0b63d2af97154c2ull, 0x3cd98ea4602fb877ull, 0x8f15d764cb39e10bull, 0x16a2bc8f54ed7365ull,
        0xab47d139ce625af9ull, 0x71dc8e24a5fb14c6ull, 0xc83af76d19b40258ull, 0x05e196cb7adf8e34ull,

        0xdea47b39f2516cc3ull, 0x438d25a6bcf8701eull, 0xf9c31e5487ad23b1ull, 0x6d5af0b29ec4174aull,
        0x12b7c89df563ea90ull, 0x87e41d36ab2985fdull, 0x3e59f7c84d102bb6ull, 0xa1cd63e2f47ab918ull,
        0x58a7d1249cb36ef2ull, 0xe41b8f73d560c547ull, 0x27fc5a9eb81432dcull, 0x9b60e3174fa9d801ull,
        0x4c2db8f15e736a95ull, 0xf5a916c72b84df3full, 0x6ab3e54d10cf2988ull, 0x135fd72aec4963b4ull,

        0x8e41ca97b25df018ull, 0xd7ab3f6409e182cfull, 0x509ce1247bd63a55ull, 0x0d72f89cb4a51ee3ull,
        0xb3e64c1d8f7907acull, 0x7a1d25e6c340b96full, 0xec53b87a146fd204ull, 0x2687de39f5b14ca1ull,
        0x99f2c4016ab87d5eull, 0x45ad179e23f604d9ull, 0xf0146be8dc527ac2ull, 0x63b9e25d41cf9387ull,
        0x1cab57f924ed061dull, 0x86d13a4eb759c0f8ull, 0xda7e8c2193b46fd4ull, 0x54c3f1976e2a85bbull,

        0x0bf6de43a9571c62ull, 0xbef1428d73c9e5d0ull, 0x70a9c51eb46f38a7ull, 0xe31d7f6489b25c19ull,
        0x2cb48e19f7d06385ull, 0x90d37a4cb52e18feull, 0x47e1c2956ab483d1ull, 0xfd6a1378ce09f24bull,
        0x6e95b4d123af67c4ull, 0x11c87fe54d92b06aull, 0x8ae31976fc4b5de7ull, 0xd4bc260f81e7a931ull,
        0x5f17c893ba2644dcull, 0x09e2457dc3fb18a8ull, 0xb7ca31e8645d9f02ull, 0x7c4de6921fab53fdull,

        0xe85f14cb36d79017ull, 0x25b9d87e4ca16b84ull, 0x93e4165ab7fd20ceull, 0x4ed7cb2198a45f73ull,
        0xf8613a9dc25eb148ull, 0x67ac52e4fb381d96ull, 0x18d93f760ca472ebull, 0x82f46bc19d5f87a1ull,
        0xdfe18c2a6743905cull, 0x53b7f1940e2dac36ull, 0x06cd28fa9154e7d9ull, 0xbd72c5e348af1b60ull,
        0x79a4e61f2dc3850dull, 0xe23b97ca56f018b2ull, 0x2e15dc74b98a624full, 0x96c84a01f35ed7a5ull,

        0x4b731f9cd62a80feull, 0xfca50d27b41739c8ull, 0x62de94f15aeb6c13ull, 0x1fb86a43cd5297bdull,
        0x8972e15cb63408e4ull, 0xd2cf37a968f19ad1ull, 0x56a1c84ebf23754cull, 0x03ed79b154cae60full,
        0xbcc48f26079d31a6ull, 0x75fa21dcb8435e98ull, 0xe6b97c4a12fd0483ull, 0x2b4de5f693780acfull,
        0x91f603ac4ebd2791ull, 0x46da8cf17a5065ebull, 0xf3e1476b25c89ab0ull, 0x6c5b129ed4af03d7ull,

        0x109ce4f87362b851ull, 0x8b37d15c2ea4f60cull, 0xd8e54b6701cf9246ull, 0x5d21f89ab4637de2ull,
        0x08cb46e1759d20bfull, 0xb26617dc8a4ef943ull, 0x7ed3412f5cb8701aull, 0xe92ac6b7431df58dull,
        0x243fd18ea9674bc0ull, 0x9c56a274d8fb0e35ull, 0x4248ef13c75ad921ull, 0xf7b31ca85e2406dbull,
        0x69d4e27f14b98364ull, 0x15af3c92e6d057feull, 0x8fd86241bc3ea905ull, 0xd35e19a7f4286c9aull,

        0x51e7c4832d9b14f7ull, 0x0c5ab1fe6743d880ull, 0xb8f31629ca507e4eull, 0x7409ed53b18fc225ull,
        0xef6428c7d95a31abull, 0x21d9f47e3ca6b58full, 0x9853c1a4f0672d14ull, 0x44ae7f19b35dc863ull,
        0xfa1805c7e24934ddull, 0x665cb39a1fd78072ull, 0x19e624d45a3bf69cull, 0x83bd71e8c4201fabull,
        0xdc49e3567f9152c1ull, 0x576a18b34deca748ull, 0x020fd9c47ab531f6ull, 0xb1e85423c69f0d8eull,

        0x7b416fc2d5e87319ull, 0xe4dc12896ab45fa4ull, 0x2875e9f31cb06dceull, 0x94a3615d8f27c0b3ull,
        0x497ef2a6c3581e09ull, 0xfe14bc73e19a54f2ull, 0x61c8d50724eb89a7ull, 0x1c3a7eb95fd246d1ull,
        0x85f1d46c30a97cb8ull, 0xdb2759e1826fc501ull, 0x55c6147ab93823edull, 0x073be8c52dfa916full,
        0xba9062d4e1475c22ull, 0x76ed19af84c30298ull, 0xe7a43cb561fd8ed4ull, 0x2d1fe6789bc4507bull
    };

    static uint64_t MakeMask(uint64_t avgSize)
    {
        if (avgSize <= 1)
            return 0;

        uint64_t bits = 0;
        uint64_t v = avgSize;
        while (v > 1)
        {
            ++bits;
            v >>= 1;
        }

        if (bits >= 64)
            return ~0ull;

        return (1ull << bits) - 1ull;
    }
}

void GoogleSetDefaultParameters(GoogleCDCParameters* parameters)
{
    if (parameters == nullptr)
        return;

    parameters->minSize = 65536;
    parameters->avgSize = 131072;
    parameters->maxSize = 262144;
}

uint64_t GoogleSubdivide(const uint8_t* data, uint64_t len, const GoogleCDCParameters* params)
{
    if (data == nullptr || params == nullptr || len == 0)
        return 0;

    const uint64_t minSize = static_cast<uint64_t>(std::max<int64_t>(0, params->minSize));
    const uint64_t avgSize = static_cast<uint64_t>(std::max<int64_t>(1, params->avgSize));
    const uint64_t maxSize = static_cast<uint64_t>(std::max<int64_t>(1, params->maxSize));

    if (len <= minSize)
        return len;

    const uint64_t searchLen = std::min<uint64_t>(len, maxSize);
    const uint64_t mask = MakeMask(avgSize);

    uint64_t h = 0;

    for (uint64_t i = minSize; i < searchLen; ++i)
    {
        h = (h << 1) + GOOGLE_GEAR[data[i]];
        if ((h & mask) == 0)
            return i + 1;
    }

    return searchLen;
}
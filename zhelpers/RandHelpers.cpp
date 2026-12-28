#include "RandHelpers.h"

namespace RAND
{
    std::default_random_engine              gRandGenerator((unsigned int)std::chrono::system_clock::now().time_since_epoch().count());
    std::exponential_distribution<double>   gExponentialDouble;
    std::mutex                              gRandGeneratorMutex;
}
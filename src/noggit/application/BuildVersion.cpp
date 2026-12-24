#include <noggit/application/BuildVersion.hpp>

// Keep the generated Git revision out of the editor and Qt translation units.
#include <revision.h>

namespace Noggit
{
  char const* buildVersion() noexcept
  {
    return STRPRODUCTVER;
  }

  char const* buildTimestamp() noexcept
  {
    return __DATE__ ", " __TIME__;
  }
}

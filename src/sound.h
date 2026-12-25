// The sounds the addon makes, played by Windows.
#pragma once

namespace sound {

// Two short rising notes, in time with the two headlight flashes.
void Flash();
// Silences it: the addon must not unload while its sound is still being read.
void Stop();

} // namespace sound

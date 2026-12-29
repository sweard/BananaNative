# The Witcher 3: Wild Hunt — Nintendo Switch 2 Edition (`040012F028BC2000`)

Version 5.01 uses SDK 22.2.0, REDengine 3, Wwise and NVN2. The profile records the main and SDK build IDs and uses the version 5 material and static shader caches.

Upstream's initial test paired the 5.01 executable with a mismatched RomFS. Clean retail copies share that main build ID and already use the lighting layout expected by the executable. Applying the same cuts to clean 5.01 broke the first lighting dispatch. Use a matching retail 5.01 ExeFS and RomFS. [Upstream removal](https://github.com/seedds/nxnative/commit/a6f744216939a8d878fc49d8803326769be3df0d).

## Validation

The initial Mac run reached the Kaer Morhen tutorial with the mismatched dump and its workarounds. Android Prepare, boot and the Kaer Morhen tutorial still need validation with a clean retail dump on the system and Turnip drivers.

## Found on this game

- [REDengine 3 version 5 shader caches](../../../docs/reference/shaders.md#redengine-3-version-5-shader-caches)

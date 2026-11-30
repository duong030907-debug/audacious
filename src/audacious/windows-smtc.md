# Windows media controls (SMTC)

Audacious can publish its current track and playback state to the Windows
System Media Transport Controls surface. Windows Quick Settings and compatible
hardware media keys can then send Play/Pause, Previous, and Next commands to
Audacious.

The integration is deliberately isolated in `windows-smtc.cc`; non-Windows
builds do not compile or link it. The initial implementation uses C++/WinRT and
the Windows SDK, so it is enabled for native MSVC builds. MinGW builds continue
to work without this optional bridge.

Configure a native Windows build with the Windows 10/11 SDK and C++/WinRT
headers available to MSVC. The bridge updates title, artist, album, and
playback state once per second. Artwork publication is not included yet.

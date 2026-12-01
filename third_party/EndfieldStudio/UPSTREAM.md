# EndfieldStudio subset

Source: https://github.com/EIHRTeam/EndfieldStudio

Revision: `2bdf7c609bf19e47d371c64997cd90780889f4b1` (MIT; see LICENSE).

The eight C# files in this directory are copied unchanged from this revision.
`reader/MapFormatParameters.cs` contains only its three release VFS format arrays,
extracted from `AnimeStudio/Crypto/CryptoHelper.cs`; other game parameters and the
full application are not included. These are public file-format constants, not
account credentials. The small reader shim and stdio entry point are local code.

EndfieldStudio credits AnimeStudio and fluffy-dumper. Their authorship is retained
in the upstream license and the reader's NOTICE.txt.

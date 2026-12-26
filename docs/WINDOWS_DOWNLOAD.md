Cosmic Co-op — Windows x64 CI test build
======================================

This is an unsigned test build, not a signed release. Download it only from
johnhandy527/cosmic-co-op's GitHub Actions runs. Windows may warn about an
unrecognized app. Review the source/run before deciding whether to run it.

1. Download the cosmic-co-op-windows-x64 artifact from a successful main build
   of "iOS port core portability" (GitHub sign-in may be required).
2. Use "Extract All" into a writable folder, such as a folder in Documents.
   Do not run from inside the ZIP or put it in Program Files.
3. Double-click Galaxy2Coop.exe. Keep data/ next to it.
4. Choose your own legally dumped USA Super Mario Galaxy 2 (SB4E01):
   - an RVZ disc image, or
   - the complete extracted disc folder containing sys/ and files/.
   You can also drag the image/folder onto the window. Allow several GB of
   free disk space. It imports game_data/ next to the executable.

No compiler, Python, or Visual C++ redistributable is needed to run this
download. Use 64-bit Windows 10/11 with an up-to-date graphics driver.
The game executable and three metadata files are included; no game code,
main.dol, disc data, saves, or costume packs are bundled.

Encrypted ISO/WBFS imports need DolphinTool from your own Dolphin installation;
it is NOT bundled. For a no-extra-tool import, first convert your own dump to
RVZ in Dolphin (right-click game > Convert File), or use Dolphin's
Properties > Filesystem > Extract Entire Disc. Unsupported RVZ compression
may also require reconversion; use Zstandard or no compression.

The build has no pre-lifted game functions. This does not disable the importer:
after import, it loads your DOL at runtime and uses the PPC JIT/interpreter.
Optional dxcompiler.dll is not bundled, so the default Graphics API "Auto"
selects Direct3D 12 in this download.
Optional character packs and some decorative art are not included.

The default room server is cosmiccoop.duckdns.org:27016, the same as the iOS
and Mac CI builds. To use another relay, change the co-op panel's "Room server"
field. This shared setting is not proof that crossplay works; no real-device
or crossplay test was run.

CI checks this exact folder from a separate temporary directory with only
Windows on PATH: the CPU self-test passes, an invented RVZ extracts correctly,
and the production importer rejects its fake DOL. These checks are NOT a real-disc
import, graphical launch, gameplay, performance, or crossplay test.

If import fails, keep the exact on-screen error and log.txt (if created), and
note the Actions run/commit and input format. Do not upload your disc, DOL,
game_data, or saves to a public issue or pull request.

licenses/ contains the notices for bundled third-party libraries.
SHA256SUMS.txt records the included files; it is not a digital signature.

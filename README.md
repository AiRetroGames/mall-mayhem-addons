# DR: Mall Mayhem — add-on source

Source code for the compiled files inside **DR: Mall Mayhem v0.1.0** (`DR-Mall-Mayhem-v0.1.0-win64.zip`), a free fan-made mod tool for Dead Rising (2016, Steam PC) by RetroNick / RomToolKit.

- Download: https://romtoolkit.com/mall-mayhem/
- Zip SHA-256: `02ec315145ae10ee964cf461a43fd52623d1825a8624883fc063832c1e9ce3f2`

Not affiliated with or endorsed by Capcom. Dead Rising is a trademark of Capcom. No game files are included here or in the zip.

## What each compiled file is

| File in the zip | What it does | Source here |
|---|---|---|
| `app/data/scoopclock/scoopclock.dll` | In-game overlay: Scoop Clock, party box, title-screen logo. Hooks the game's Direct3D 11 Present / ResizeBuffers and reads game memory to draw text. | `scoopclock/scoopclock.c` |
| `app/data/rogueshop/rogueshop.dll` | Boss Hunt mode: shop, hunt rules, pause menu, Security Room props. Reads and writes game memory inside the game process. | `rogueshop/rogueshop.c` (includes `hunt.c`, `pausemenu.c`, `srprops.c`) |
| `app/bin/DeadRisingLauncher.exe` | 5 KB starter that loads DeadRisingEx.dll from the game folder (only used if the player picks the DeadRisingEx launch option). | `launcher/DrexStart.cs` |
| `python/python.exe`, `python/pythonw.exe` | The official embeddable Python 3.11, Authenticode-signed by the Python Software Foundation (unchanged). | python.org |
| `Mall Mayhem.cmd` | 3-line starter: `cd /d "%~dp0"` then `start "" "python\pythonw.exe" "launcher.py"`. | in the zip, plain text |

The DLLs are loaded only into the player's own `DeadRising.exe`. They make no network connections. The rest of the tool is plain Python and JavaScript, readable in the zip.

## Build

Windows, [WinLibs mingw-w64 gcc](https://winlibs.com/) on PATH:

```
gcc -O2 -shared -static -static-libgcc -s -Wall -Wno-format-truncation -o scoopclock.dll scoopclock/scoopclock.c -ldxguid -luuid
gcc -O2 -shared -static -static-libgcc -s -Wall -Wno-format-truncation -Wno-stringop-truncation -o rogueshop.dll rogueshop/rogueshop.c -ldxguid -luuid -lwinmm
```

The C# starter, with the .NET Framework compiler (`C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe`):

```
csc /nologo /platform:x64 /target:winexe /out:DeadRisingLauncher.exe launcher/DrexStart.cs
```

## SHA-256 of the compiled files in the v0.1.0 zip

```
3deb1dd903635650a484d9c240da49956a3b93c8e6ed62ed64f94eafd437c017  app/data/scoopclock/scoopclock.dll
8152d339c38286798243559c655e7efda0b64fee33580ea0dc2b60df50089d1f  app/data/rogueshop/rogueshop.dll
6b20fa43d01274be81d322058d36bdbd8733186aa3b4591ef893d8869d4badf4  app/bin/DeadRisingLauncher.exe
bf1b03022cadfc18049a7f0ecf1f3134c7676fcb6ff6c6941ae7f77e21285c73  python/python.exe
14a89eda72e385f76bf15a7c4fd539c48837cf5df444a16f28c5b94f29799550  python/pythonw.exe
```

Rebuilt binaries can differ byte-for-byte from these (compiler version, build time stamp); the source is the same.

The code was written with help from AI (Claude by Anthropic); every feature was designed and play-tested by RetroNick.

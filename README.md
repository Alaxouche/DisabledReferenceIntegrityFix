## Requirements

- Skyrim Special Edition (SE/AE/VR)
- SKSE
- XMake 3.0.1+
- C++23 Compiler (MSVC or Clang-CL)

## Building

### Clone the Repository
```batch
git clone --recurse-submodules <repository-url>
cd DisabledReferenceIntegrityFix
```

### Build with XMake
Pick one runtime per build (the combined SE+AE build does not compile against
CommonLibSSE-NG 7.5.x). Run from cmd/PowerShell, not Git Bash (xmake would
detect the msys platform):
```batch
xmake f -p windows -a x64 -m releasedbg --skyrim_ae=y
xmake build
```
Use `--skyrim_se=y` or `--skyrim_vr=y` for the other builds.

The compiled DLL will be generated in `build/windows/x64/releasedbg/`

### Generate Visual Studio Project (Optional)
```batch
xmake project -k vsxmake
```

### Upgrade Dependencies (Optional)
```batch
xmake repo --update
xmake require --upgrade
```

## Building Output

Set environment variables to redirect build output:

- `XSE_TES5_GAME_PATH`: Path to Skyrim SE installation
- `XSE_TES5_MODS_PATH`: Path to Mod Manager mods folder

## Technical Details

- **Framework**: CommonLibSSE-NG
- **Language**: C++23
- **API**: SKSE64 Plugin Interface
- **Build System**: XMake
- **Load Path**:
	- `TESObjectREFR::Load` notes which references their own author disabled.
	- Early `TESObjectREFR::InitItemImpl` pre-normalization for refs still pre-live.
	- Early `TESObjectREFR::Load3D` gate to block invalid refs before 3D load.
	- Cell pass on the main thread, after each cell load and after a save load, for what the hooks missed.
